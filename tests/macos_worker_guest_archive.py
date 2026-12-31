"""在真实固定缓存上验证 macOS 资源封存，不构建应用或启动助手。"""
import hashlib
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "scripts/worker-guest"
BLOCK = 1024 * 1024
GAP_OFFSET = 89826755


def measure(stream):
    digest = hashlib.sha256()
    size = 0
    for block in iter(lambda: stream.read(BLOCK), b""):
        size += len(block)
        digest.update(block)
    return size, digest.hexdigest()


def identity(path):
    with path.open("rb") as stream:
        return measure(stream)


def pins(filename, names):
    rows = [row.split() for row in (ASSETS / filename).read_text().splitlines()]
    assert tuple(name for _, name in rows) == tuple(names)
    return {name: digest for digest, name in rows}


def check_bundled(resources, names):
    """Debug 和 Release 使用同一组安装后摘要，并要求系统 gzip 能读完全部成员。"""
    for name, expected in pins("bundled-assets.sha256", names).items():
        assert identity(resources / name)[1] == expected, name
        print("PASS", name, expected)
    with subprocess.Popen(["/usr/bin/gzip", "-dc", resources / names[1]], stdout=subprocess.PIPE) as proc:
        actual = measure(proc.stdout)
        assert proc.wait() == 0
    assert actual == (268858316, "bf7d8fcaec8e5c1f7eff93049cae4abaf79d5206e5859ec3eba7274a5dea9d70")
    print("PASS macOS gzip read all three members", *actual)


def check_recovery(folder, source, normalized):
    # 只执行真实配方的追加步骤。旧镜像中的填充必须清除，新增层前也不能再补齐。
    sys.path.insert(0, str(ROOT / "scripts"))
    recipe = runpy.run_path(str(ROOT / "scripts/build-macos-dsh-recovery-guest.py"))
    overlay = folder / "overlay"
    overlay.mkdir()
    marker = b"worker archive test\n"
    (overlay / "marker").write_bytes(marker)
    result = folder / "recovery.gz"
    recipe["append_overlay"](source, overlay, result)
    with result.open("rb") as combined, normalized.open("rb") as base:
        for block in iter(lambda: base.read(BLOCK), b""):
            assert combined.read(len(block)) == block
        member = zlib.decompressobj(31)
        payload = member.decompress(combined.read())
        assert member.eof and not member.unused_data and marker in payload and b"TRAILER!!!" in payload
    print("PASS recovery appends one complete gzip member immediately after the normalized base")


def main():
    if not __debug__ or len(sys.argv) > 2:
        sys.exit("请启用断言并至多指定一个 Worker 缓存目录")
    cache = Path(sys.argv[1]).resolve() if len(sys.argv) == 2 else ROOT / "build/native-deps/worker-guest"
    subprocess.run([sys.executable, "-B", ASSETS / "restore.py", "--check-cache", cache], check=True)
    inputs = pins("default-assets.sha256", ("kernel", "initramfs.gz"))
    assert identity(cache / "kernel")[1] == inputs["kernel"]
    source = cache / "initramfs.gz"
    original_source = identity(source)
    names = ("worker-guest-kernel", "worker-guest-base.gz")
    tool = ROOT / "scripts/macos-workspace-helper-seal.sh"
    with tempfile.TemporaryDirectory(prefix="worker-archive-") as folder:
        resources = Path(folder).resolve()
        target = resources / names[1]
        shutil.copyfile(cache / "kernel", resources / names[0])

        def install(path):
            subprocess.run(["/bin/sh", tool, "--install-ramdisk", path, target], check=True)
            assert not target.is_symlink() and target.stat().st_nlink == 1
            assert not list(resources.glob("*.next.*"))

        if original_source[1] != inputs[source.name]:
            # 当前发行镜像已经连续。用临时样本重现旧格式，继续独立校验原始缓存的转换路径。
            assert original_source[1] == pins("bundled-assets.sha256", names)[names[1]]
            install(source)
            assert identity(target) == original_source
            source = resources / "initramfs.gz"
            with (cache / source.name).open("rb") as current, source.open("xb") as old:
                remaining = GAP_OFFSET
                while remaining:
                    part = current.read(min(remaining, BLOCK))
                    assert part
                    old.write(part)
                    remaining -= len(part)
                old.write(b"\0")
                shutil.copyfileobj(current, old)
            print("PASS restored normalized image is byte stable")
        assert identity(source)[1] == inputs[source.name]
        install(source)
        check_bundled(resources, names)
        with source.open("rb") as old, target.open("rb") as new:
            remaining = GAP_OFFSET
            while remaining:
                size = min(remaining, BLOCK)
                assert old.read(size) == new.read(size)
                remaining -= size
            assert old.read(1) == b"\0" and old.read() == new.read()
        original = identity(target)
        install(target)
        assert identity(target) == original
        print("PASS only one padding byte removed, repeated installation is byte stable")
        check_recovery(resources, source, target)

        # 保留相同长度、分隔符和 gzip 头，仅改变一个时间戳字节，不能按布局猜测并修改。
        custom = resources / "custom.gz"
        shutil.copyfile(source, custom)
        with custom.open("r+b") as stream:
            stream.seek(4)
            changed = stream.read(1)[0] ^ 1
            stream.seek(4)
            stream.write(bytes([changed]))
        expected = identity(custom)
        install(custom)
        assert identity(target) == identity(custom) == expected
        assert identity(source)[1] == inputs[source.name]
        assert identity(cache / "initramfs.gz") == original_source
        print("PASS same-sized custom image and pinned input unchanged")


if __name__ == "__main__":
    main()
