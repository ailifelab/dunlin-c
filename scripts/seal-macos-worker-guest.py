#!/usr/bin/env python3
"""Stage the trusted build inputs before signing the enclosing macOS app."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

from macos_workspace_runner import WORKER, helper_file, seal_helper, verify_helper


def stage(app, kernel, base):
    helper = helper_file(app, WORKER)
    if helper is None:
        raise ValueError("Worker guest helper is missing")
    verify_helper(helper, WORKER)
    resources = app / "Contents/Resources"
    resources.mkdir(exist_ok=True)
    if resources.resolve() != resources:
        raise ValueError("Application resources must be a real directory")

    def install(name, source):
        if not source.is_file() or source.stat().st_size not in range(1, 128 * 1024 * 1024 + 1):
            raise ValueError("Missing or oversized worker guest image input: " + str(source))
        with tempfile.NamedTemporaryFile(dir=resources, delete=False) as output:
            temporary = Path(output.name)
        try:
            shutil.copyfile(source, temporary)
            temporary.chmod(0o644)
            temporary.replace(resources / name)
        finally:
            temporary.unlink(missing_ok=True)

    install(WORKER.image_names[0], kernel)
    # 与 Xcode 共用基础镜像转换和原子替换，助手及清单仍由本入口独立核验。
    tool = Path(__file__).resolve().with_name("macos-workspace-helper-seal.sh")
    subprocess.run(["/bin/sh", tool, "--install-ramdisk", base, resources / WORKER.image_names[1]],
                   check=True)
    seal_helper(app, WORKER)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("base", type=Path)
    args = parser.parse_args()
    stage(args.app.resolve(strict=True), args.kernel, args.base)
