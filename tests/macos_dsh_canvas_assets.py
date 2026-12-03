"""Exercise native staging against the pinned browser toolchain without editing it."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


def files(directory):
    return {
        path.relative_to(directory).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in directory.rglob("*")
        if path.is_file() and path.name != ".DS_Store"
    }


def main(tool, web, spec, scratch):
    package = Path("node_modules/@tldraw/assets")
    license_name = "tldraw-5.3.0-LICENSE.md"
    notice_paths = [Path("notices") / license_name, Path("static-assets.json")]

    def run(source, source_spec, output):
        (output / "licenses").mkdir(parents=True)
        return subprocess.run(
            [tool, "canvas-assets", source, source_spec, output],
            capture_output=True, text=True, timeout=20,
        )

    with TemporaryDirectory(prefix="canvas-fixture-", dir=scratch) as directory:
        root = Path(directory)
        negative_web = root / "toolchain"
        negative_spec = root / "spec"
        (negative_spec / "notices").mkdir(parents=True)
        for path in [*notice_paths, Path("package-lock.json")]:
            shutil.copyfile(spec / path, negative_spec / path)
        shutil.copytree(web / package, negative_web / package)

        installed = negative_web / package
        (installed / "fonts/.DS_Store").write_text("not part of the shipped asset")
        output = root / "valid"
        result = run(negative_web, negative_spec, output)
        assert result.returncode == 0, result.stderr
        categories = ["fonts", "icons", "translations", "embed-icons", "watermarks"]
        expected = {
            f"{name}/{path}": digest
            for name in categories
            for path, digest in files(web / package / name).items()
        }
        assert files(output / "tldraw/5.3.0") == expected
        assert not list(output.rglob(".DS_Store"))
        assert (output / "licenses" / license_name).read_bytes() == (spec / notice_paths[0]).read_bytes()
        assert (output / "licenses/tldraw-assets-provenance.json").read_bytes() == (spec / notice_paths[1]).read_bytes()
        print(f"PASS {len(expected)} resource hashes and both provenance files match the pinned inputs")

        def reject(label, expected_message):
            destination = root / label
            result = run(negative_web, negative_spec, destination)
            assert result.returncode == 1 and expected_message in result.stderr, (label, result)
            assert not list((destination / "licenses").iterdir())
            print(f"PASS {label} rejected before a complete stage was available")

        fonts = installed / "fonts"
        held = root / "held-fonts"
        fonts.rename(held)
        reject("missing-fonts", "asset directory: fonts")
        fonts.symlink_to(held)
        reject("symlink-fonts", "asset directory: fonts")
        fonts.unlink()
        held.rename(fonts)
        (fonts / "alias.woff").symlink_to(next(path for path in fonts.iterdir() if path.is_file()))
        reject("nested-source-link", "asset directory: fonts")
        (fonts / "alias.woff").unlink()

        for path, key in [(negative_spec / "static-assets.json", "integrity"),
                          (installed / "package.json", "version")]:
            source = path.read_bytes()
            document = json.loads(source)
            document[key] = "unexpected"
            path.write_text(json.dumps(document))
            reject(f"wrong-{key}", "asset identity or license")
            path.write_bytes(source)
        (negative_spec / notice_paths[0]).write_text("wrong notice")
        reject("wrong-license", "asset identity or license")


if __name__ == "__main__":
    main(*(Path(arg).resolve(strict=True) for arg in sys.argv[1:]))
