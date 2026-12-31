"""Exercise the nested helper signature gate with isolated ad hoc artifacts."""
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from macos_workspace_runner import (RUNTIME_TOOL, Helper, WORKER, digest_file, seal_helper,
                                    verify_digest, verify_helper)


FIXTURE = Helper("fixture-runner", "org.dunlin.test.runner",
                 Path(__file__).resolve().parents[1] / "dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements")


def sign(path, identifier, entitlements, *, runtime=True):
    options = ["--options", "runtime"] if runtime else []
    subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", *options,
                    "--identifier", identifier, "--entitlements", entitlements, path],
                   check=True, capture_output=True)


def check_flag_tokens():
    cases = (
        (b"CodeDirectory flags=0x10002(adhoc,runtime)", 0),
        (b"CodeDirectory flags=0x2(adhoc)", 1),
        (b"CodeDirectory flags=0x2(adhoc), runtime version=1", 1),
        (b"CodeDirectory flags=0x10002(adhoc, runtime)", 1),
        (b"CodeDirectory flags=0x2(adhoc) flags=0x10002(adhoc,runtime)", 1),
        (b"", 1),
    )
    for output, status in cases:
        result = subprocess.run(["/bin/sh", RUNTIME_TOOL], input=output)
        assert result.returncode == status, output
    print("PASS first flags field and exact runtime token")


def main():
    check_flag_tokens()
    policy, guest = FIXTURE, WORKER
    with tempfile.TemporaryDirectory(prefix="macos-helper-runtime-") as folder:
        app = Path(folder).resolve() / "Synthetic product.app"
        helper = app / "Contents/Helpers" / policy.name
        helper.parent.mkdir(parents=True)
        source = Path(folder) / "main.c"
        source.write_text("int main(void) { return 0; }\n")
        executable = Path(folder) / "fixture"
        subprocess.run(["xcrun", "clang", source, "-o", executable], check=True)

        cases = (
            ("valid", policy.identifier, policy.entitlements, True, None),
            ("no hardened runtime", policy.identifier, policy.entitlements, False, ValueError),
            ("different entitlements", policy.identifier, guest.entitlements, True, ValueError),
            ("different identifier", guest.identifier, policy.entitlements, True,
             subprocess.CalledProcessError),
        )
        manifest = digest_file(app, policy)
        for label, identifier, entitlements, runtime, error in cases:
            shutil.copy2(executable, helper)
            sign(helper, identifier, entitlements, runtime=runtime)
            shown = subprocess.run(["/usr/bin/codesign", "-d", "--xml", "--entitlements", "-",
                                    "--verbose=2", helper], check=True, capture_output=True)
            flags = re.search(rb" flags=0x[0-9a-f]+\(([^)]*)\)", shown.stderr)
            baseline = bool(flags and b"runtime" in flags[1].split(b","))
            assert baseline == runtime
            native = subprocess.run(["/bin/sh", RUNTIME_TOOL], input=shown.stderr)
            assert native.returncode == (0 if baseline else 1), label
            try:
                seal_helper(app, policy)
            except (ValueError, subprocess.CalledProcessError) as exc:
                assert type(exc) is error, (label, exc)
                if error is ValueError:
                    assert str(exc) == "wrong hardened runtime entitlements: " + policy.name
            else:
                assert error is None, label
                verify_helper(helper, policy)
                verify_digest(app, helper, policy)
                expected = hashlib.sha256(helper.read_bytes()).digest()
                with patch.dict("os.environ", {"TMPDIR": str(Path(folder) / "absent")}):
                    try:
                        seal_helper(app, policy)
                    except subprocess.CalledProcessError as exc:
                        assert exc.returncode == 2
                    else:
                        raise AssertionError("failed runtime tool setup accepted the signature")
                print("PASS runtime tool setup failure, prior manifest preserved")
            assert manifest.read_bytes() == expected, label
            print("PASS", label)


if __name__ == "__main__":
    main()
