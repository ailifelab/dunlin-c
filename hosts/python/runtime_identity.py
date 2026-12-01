"""Measure a pre-enrolled macOS CPython installation before loading extensions."""
import ctypes
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import stat
import subprocess
import sys

MANAGED_ROOT = Path("/usr/local/libexec/dunlin-python-runtime")


def signature(info):
    return (info.st_dev, info.st_ino, info.st_mode, info.st_nlink, info.st_size,
            info.st_mtime_ns, info.st_ctime_ns)


def file_digest(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "rb") as stream:
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode) or before.st_nlink != 1:
            raise ValueError("managed runtime member must be a regular file")
        digest = hashlib.sha256()
        while block := stream.read(1024 * 1024):
            digest.update(block)
        if signature(before) != signature(os.fstat(fd)):
            raise ValueError("managed runtime changed during verification")
    return digest.hexdigest()


def closure_digest(root, assets, build, version, require_root_owned=False):
    """Hash the exact installation tree and the bytes of named trusted assets."""
    if root.resolve(strict=True) != root or not root.is_dir():
        raise ValueError("managed runtime root must be canonical")
    digest = hashlib.sha256()

    def add(*parts):
        digest.update(json.dumps(parts,ensure_ascii=True,separators=(",",":")).encode()+b"\n")

    add("dunlin-macos-managed-python-v1", "arm64", build, version)
    for role, path in sorted(assets.items()):
        add("asset",role,file_digest(path))

    def visit(directory, parts):
        directory_info = directory.lstat()
        before=signature(directory_info)
        if require_root_owned and (directory_info.st_uid != 0 or directory_info.st_mode & 0o022):
            raise ValueError("managed runtime directory is writable outside the installer")
        for child in sorted(directory.iterdir(),key=lambda item:item.name):
            relative=parts+(child.name,)
            info=child.lstat()
            if require_root_owned and (info.st_uid != 0 or
                (not stat.S_ISLNK(info.st_mode) and info.st_mode & 0o022)):
                raise ValueError("managed runtime member is writable outside the installer")
            if stat.S_ISLNK(info.st_mode):
                link=os.readlink(child)
                if os.path.isabs(link) or root not in child.resolve(strict=True).parents:
                    raise ValueError("managed runtime link leaves closure")
                add("link",relative,link)
            elif stat.S_ISDIR(info.st_mode):
                add("directory",relative,stat.S_IMODE(info.st_mode))
                visit(child,relative)
            elif stat.S_ISREG(info.st_mode):
                add("file",relative,stat.S_IMODE(info.st_mode),file_digest(child))
            else:
                raise ValueError("unsupported managed runtime member")
        if before!=signature(directory.lstat()):
            raise ValueError("managed runtime directory changed during verification")

    visit(root,())
    return digest.hexdigest()


def validate_paths(root, import_paths, images):
    for entry in import_paths:
        path=Path(entry)
        if not path.is_absolute() or root not in path.resolve().parents:
            raise ValueError("Python import location is outside the managed runtime")
    for image in images:
        path=Path(image)
        if not path.is_absolute():
            raise ValueError("native image path is not absolute")
        resolved = path.resolve()
        if not any(base in resolved.parents for base in (root, Path("/usr/lib"), Path("/System/Library"))):
            raise ValueError("native image is outside the managed or operating-system runtime")


def loaded_images():
    dyld=ctypes.CDLL(None)
    count=dyld._dyld_image_count
    count.argtypes=[]
    count.restype=ctypes.c_uint32
    name=dyld._dyld_get_image_name
    name.argtypes=[ctypes.c_uint32]
    name.restype=ctypes.c_char_p
    return [os.fsdecode(name(index)) for index in range(count())]


def verify_runtime(expected, worker, driver):
    if not re.fullmatch(r"[0-9a-f]{64}",expected) or sys.platform!="darwin" or platform.machine()!="arm64":
        raise ValueError("unsupported managed runtime")
    if not (sys.flags.isolated and sys.flags.no_site and sys.dont_write_bytecode):
        raise ValueError("managed Python must use -I -S -B")
    interpreter=MANAGED_ROOT/"bin"/"python3"
    if Path(sys.executable).resolve(strict=True)!=interpreter.resolve(strict=True):
        raise ValueError("selected interpreter does not match the managed installation")
    validate_paths(MANAGED_ROOT,sys.path,loaded_images())
    try:
        build=subprocess.check_output(["/usr/bin/sw_vers","-buildVersion"],text=True,timeout=5).strip()
    except subprocess.SubprocessError as error:
        raise ValueError("macOS build could not be read") from error
    if not re.fullmatch(r"[A-Za-z0-9]+",build):
        raise ValueError("invalid macOS build")
    observed=closure_digest(MANAGED_ROOT,{"worker":worker,"driver":driver,"verifier":Path(__file__)},
                            build,platform.python_version(),require_root_owned=True)
    if observed!=expected:
        raise ValueError("managed runtime identity changed")
    return observed
