"""从本地已验证的发行包恢复离线 Worker 镜像。"""
import errno
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# 同版本不同签名的发行包不能共用身份。优先检查当前发行包，损坏时不得回退到旧包。
RELEASES = {
    "0.4.1": ("5e385b93efd6b3eb227e13c3ddcb131ca572d91b6ff72e0bb9fa8d18719ca120", "bundled"),
    "0.4.0": ("f97f9f64fc50eb7b616f16abdfbe299ade76f1b4f90888a686f6a0b7f1151fe5", "default"),
}
NAMES = ("kernel", "initramfs.gz")


def local_image():
    for version in RELEASES:
        image = Path(f"dist/macos/release-{version}/Dunlin-Copilot-{version}-arm64.dmg")
        if os.path.lexists(image):
            return image
    return None


def digest(path):
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"需要常规文件 {path}")
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def verified_image(image):
    actual = digest(image)
    for version, (expected, kind) in RELEASES.items():
        if image.name == f"Dunlin-Copilot-{version}-arm64.dmg" and actual == expected:
            return kind
    print(f"{image}: FAILED")
    raise ValueError("离线镜像与指定版本的固定摘要不一致")


def pins(kind):
    file = Path(__file__).with_name(kind + "-assets.sha256")
    rows = [line.split() for line in file.read_text().splitlines()]
    names = NAMES if kind == "default" else ("worker-guest-kernel", "worker-guest-base.gz")
    if tuple(name for _, name in rows) != names:
        raise ValueError(f"镜像清单内容不完整 {file}")
    return tuple(value for value, _ in rows)


def check_cache(cache, kind=None):
    # 原始配方和已封存镜像分别按整对校验，不允许跨清单混搭。
    if cache.is_symlink() or not cache.is_dir():
        raise ValueError(f"无效的缓存目录 {cache}")
    actual = tuple(digest(cache / name) for name in NAMES)
    for source in ((kind,) if kind else ("default", "bundled")):
        if actual == pins(source):
            for name in NAMES:
                print(f"{name}: OK")
            return
    print("Worker guest cache: FAILED")
    raise ValueError("Worker 镜像对不符合固定清单")


def restore(image, cache):
    kind = verified_image(image)
    cache.parent.mkdir(parents=True, exist_ok=True)
    # 挂载点与临时缓存分离，卸载失败时保留挂载点供排查。
    mount = Path(tempfile.mkdtemp(prefix="worker-mount-", dir=cache.parent)).resolve()
    try:
        subprocess.run(["/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-noautoopen",
                        "-mountpoint", mount, image], check=True)
    except BaseException:
        mount.rmdir()
        raise
    try:
        if not os.path.ismount(mount) or not os.statvfs(mount).f_flag & os.ST_RDONLY:
            raise RuntimeError("无法确认 Worker 安装卷为只读")
        app = mount / "Dunlin Copilot.app"
        subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", app], check=True)
        resources = app / "Contents/Resources"
        with tempfile.TemporaryDirectory(dir=cache.parent) as tmp:
            pair = Path(tmp) / "images"
            pair.mkdir()
            shutil.copyfile(resources / "worker-guest-kernel", pair / "kernel")
            shutil.copyfile(resources / "worker-guest-base.gz", pair / "initramfs.gz")
            check_cache(pair, kind)
            # 原子发布整对文件。并行构建抢先发布时，由调用方再次核验实际缓存。
            try:
                pair.rename(cache)
            except OSError as error:
                if error.errno not in (errno.EEXIST, errno.ENOTEMPTY):
                    raise
                check_cache(cache)
    finally:
        subprocess.run(["/usr/bin/hdiutil", "detach", mount], check=True)
        mount.rmdir()


if __name__ == "__main__":
    if sys.argv[1:] == ["--verified-image"]:
        image = local_image()
        if image is None:
            sys.exit("缺少本地发行镜像")
        verified_image(image)
        print(image)
    elif len(sys.argv) == 3 and sys.argv[1] == "--check-cache":
        check_cache(Path(sys.argv[2]))
    elif len(sys.argv) == 3 and sys.argv[1] == "--local":
        image = local_image()
        if image is None:
            sys.exit(3)
        restore(image, Path(sys.argv[2]))
    elif len(sys.argv) == 3:
        restore(Path(sys.argv[1]), Path(sys.argv[2]))
    else:
        sys.exit("用法: restore.py <镜像或 --local> <缓存目录> | --check-cache <缓存目录> | --verified-image")
