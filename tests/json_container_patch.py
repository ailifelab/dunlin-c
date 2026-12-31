"""核验 macOS 和 Linux 对内置 JSON 依赖的双阶段补丁是否得到同一份源码。"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def digest(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("deps_inputs", type=Path)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    spec = args.root / "vendor/native-macos/json-c-release-free.json"
    pins = json.loads((spec.parent / "pins.json").read_bytes())["dependencies"]
    pin, = [dep for dep in pins if dep["name"] == "json-c"]
    assert digest(args.archive.read_bytes()) == pin["sha256"]
    patch = json.loads(spec.read_bytes())
    with tarfile.open(args.archive) as archive:
        original = archive.extractfile("json-c-" + pin["version"] + "/json_object.c").read()
    assert digest(original) == patch["original_sha256"]
    intermediate = original.replace(patch["old"].encode(), patch["new"].encode())
    second = patch["root_ownership"]
    assert digest(intermediate) == patch["patched_sha256"] == second["original_sha256"]
    final = intermediate.replace(second["old"].encode(), second["new"].encode())
    assert digest(final) == second["patched_sha256"]
    with tempfile.TemporaryDirectory() as directory:
        target = Path(directory) / "json_object.c"
        modes = [
            [sys.executable, "-B", "-O", args.root / "scripts/patch-json-c.py", Path(directory)],
            [args.deps_inputs, "patch", spec, target],
        ]
        for index, command in enumerate(modes):
            for data in (original, intermediate, final):
                target.write_bytes(data)
                subprocess.run(command, check=True)
                assert target.read_bytes() == final
            for data in (b"", original + b" ", intermediate + b" ", final + b" "):
                target.write_bytes(data)
                result = subprocess.run(command, stderr=subprocess.PIPE)
                assert result.returncode != 0 and target.read_bytes() == data
            print("PASS", index, "original, intermediate, idempotent, 4 rejected inputs", digest(final))


if __name__ == "__main__":
    main()
