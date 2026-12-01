"""Exercise the build tool's manifest format and artifact admission."""
import hashlib
import os
from pathlib import Path
import stat
import subprocess
import tempfile


TOOL = Path(__file__).resolve().parents[1] / "scripts/macos-helper-digest.sh"


def run(operation, manifest, *inputs, succeeds=True):
    result = subprocess.run(["/bin/sh", TOOL, operation, manifest, *inputs], capture_output=True)
    assert result.returncode == (0 if succeeds else 1), result


def main():
    with tempfile.TemporaryDirectory(prefix="macos-helper-digest-") as folder:
        root = Path(folder).resolve()
        resources = root / "Resources with spaces"
        resources.mkdir()
        manifest = resources / "fixture.sha256"
        helper, kernel, base = (resources / name for name in ("helper", "kernel", "base"))
        for path, content in zip((helper, kernel, base), (b"helper", b"kernel", b"base")):
            path.write_bytes(content)

        for inputs in ((helper,), (helper, kernel, base)):
            expected = b"".join(hashlib.sha256(path.read_bytes()).digest() for path in inputs)
            run("seal", manifest, *inputs)
            run("verify", manifest, *inputs)
            assert manifest.read_bytes() == expected
            assert stat.S_IMODE(manifest.stat().st_mode) == 0o644
            for altered in (expected[:-1], expected + b"0", b"0" * len(expected)):
                manifest.write_bytes(altered)
                run("verify", manifest, *inputs, succeeds=False)
            run("seal", manifest, *inputs)
        print("PASS helper and ordered worker SHA-256 bytes, mode, replace and exact verification")

        expected = manifest.read_bytes()
        alias = resources / "alias"
        alias.symlink_to(kernel)
        run("seal", manifest, helper, alias, base, succeeds=False)
        alias.unlink()
        os.link(kernel, alias)
        run("seal", manifest, helper, kernel, base, succeeds=False)
        alias.unlink()
        run("seal", manifest, helper, alias, base, succeeds=False)
        alias.touch()
        run("seal", manifest, helper, alias, base, succeeds=False)
        with alias.open("wb") as image:
            image.truncate(128 * 1024 * 1024 + 1)
        run("seal", manifest, helper, alias, base, succeeds=False)
        assert manifest.read_bytes() == expected
        alias.unlink()

        alias.symlink_to(manifest)
        run("verify", alias, helper, kernel, base, succeeds=False)
        run("seal", alias, helper, kernel, base, succeeds=False)
        assert alias.is_symlink()
        alias.unlink()
        os.link(manifest, alias)
        run("verify", manifest, helper, kernel, base, succeeds=False)
        run("seal", manifest, helper, kernel, base, succeeds=False)
        alias.unlink()
        alias.symlink_to(resources, target_is_directory=True)
        run("seal", alias / manifest.name, helper, kernel, base, succeeds=False)
        run("verify", alias / manifest.name, helper, kernel, base, succeeds=False)
        assert manifest.read_bytes() == expected
        assert not list(resources.glob(".helper-digest.*"))
        print("PASS missing, oversized and aliased artifact rejection, old digest preserved")


if __name__ == "__main__":
    main()
