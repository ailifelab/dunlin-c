#!/usr/bin/env python3
"""Compare the macOS PCRE2 cache selector with the frozen warm producer."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
PIN = Path("vendor/native-macos/pcre2.json")
PRODUCER = Path("scripts/build-macos-pcre2.py")
WRAPPER = Path("scripts/build-macos-pcre2.sh")
SELECTOR = Path("scripts/macos-pcre2-cache.c")
CACHE_HEADER = Path("scripts/macos-build-cache.h")
CACHE_FILES_HEADER = Path("scripts/macos-build-files.h")
BASE = Path("build/native-deps")
ARTIFACTS = ("LICENSE", "include/pcre2.h", "lib/libpcre2-8.a")
INPUTS = (PIN, PRODUCER, WRAPPER, SELECTOR, CACHE_HEADER, CACHE_FILES_HEADER)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def output(*command, env=None):
    return subprocess.check_output(command, text=True, env=env).strip()


def tool_settings(env=None):
    return (
        output("xcrun", "--show-sdk-version", env=env),
        output("xcrun", "--show-sdk-path", env=env),
        output("xcrun", "--find", "clang", env=env),
        output("xcrun", "clang", "--version", env=env),
        output("cmake", "--version", env=env),
    )


def expected_key(settings):
    sdk, sdk_path, clang, compiler, cmake = map(str.strip, settings)
    return {
        "arch": os.uname().machine,
        "builder_sha256": digest(ROOT / PRODUCER),
        "clang": clang,
        "cmake": cmake.splitlines()[0],
        "compiler": compiler.splitlines()[0],
        "pin_sha256": digest(ROOT / PIN),
        "sdk": sdk,
        "sdk_path": str(Path(sdk_path).resolve(strict=True)),
    }


def prefix_name(key):
    pin = json.loads((ROOT / PIN).read_bytes())
    identity = hashlib.sha256(json.dumps(key, sort_keys=True).encode()).hexdigest()[:16]
    return f"pcre2-{pin['version']}-macos{pin['deployment']}-{key['arch']}-{identity}"


def snapshot(prefix):
    return {name: digest(prefix / name) for name in ("manifest.json", *ARTIFACTS)}


def write_manifest(prefix, change):
    path = prefix / "manifest.json"
    manifest = json.loads(path.read_bytes())
    change(manifest)
    path.write_text(json.dumps(manifest))


def replace_alias(path, target):
    if path.is_dir():
        shutil.rmtree(path)
    else:
        path.unlink()
    path.symlink_to(target)


def expect(command, env, code, stdout=b"", diagnostic=b""):
    result = subprocess.run(command, env=env, capture_output=True, timeout=30)
    assert (result.returncode, result.stdout) == (code, stdout), result
    assert diagnostic in result.stderr, result
    return result.stdout


def unexpected_fetch(*_):
    raise AssertionError("legacy comparison attempted a cold download")


def main(real_prefix):
    native = real_prefix.parent / "macos26"
    legacy = importlib.util.spec_from_file_location("legacy_pcre2", ROOT / PRODUCER)
    producer = importlib.util.module_from_spec(legacy)
    legacy.loader.exec_module(producer)
    producer.fetch = unexpected_fetch

    settings = tool_settings()
    key = expected_key(settings)
    assert real_prefix.name == prefix_name(key), (real_prefix, key)
    assert json.loads((real_prefix / "manifest.json").read_bytes())["key"] == key
    producer.verify(real_prefix, key)
    original = snapshot(real_prefix)
    print("toolchain key", json.dumps(key, sort_keys=True))
    print("real prefix", real_prefix)
    for relative, sha in original.items():
        print(sha, relative)
    for relative in INPUTS:
        print(digest(ROOT / relative), relative)
    print(digest(native / "lib/libjson-c.a"), "native libjson-c.a")

    with tempfile.TemporaryDirectory(prefix="pcre2-test.") as directory:
        owned = Path(directory).resolve()
        workspace = owned / "workspace"
        for relative in INPUTS:
            destination = workspace / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, destination)
        fake_bin = owned / "bin"
        fake_bin.mkdir()
        marker = owned / "cold-invocations"
        tmp = owned / "tmp"
        tmp.mkdir()
        fake = fake_bin / "python3"
        fake.write_text(
            '#!/bin/sh\nset -eu\nprintf "invoked\\n" >> "$FIXTURE_MARKER"\n'
            '[ "$#" -eq 2 ] && [ "$1" = -B ] && '
            '[ "$2" = scripts/build-macos-pcre2.py ]\n'
            'printf "/untrusted/producer/stdout\\n"\n'
            '[ "$FIXTURE_MODE" != failure ] || exit 17\n'
            '[ "$FIXTURE_MODE" != empty ] || exit 0\n'
            'cp -R "$FIXTURE_SOURCE" "$FIXTURE_DEST"\n'
            '[ "$FIXTURE_MODE" != corrupt ] || printf bad >> "$FIXTURE_DEST/LICENSE"\n'
        )
        fake.chmod(0o755)
        base = workspace / BASE
        base.mkdir(parents=True)
        prefix = base / real_prefix.name
        env = dict(os.environ, PATH=f"{fake_bin}:{os.environ['PATH']}", TMPDIR=str(tmp),
                   FIXTURE_MARKER=str(marker), FIXTURE_SOURCE=str(real_prefix),
                   FIXTURE_DEST=str(prefix), FIXTURE_MODE="failure")
        normal = ["sh", str(workspace / WRAPPER), str(native)]
        offline = normal[:-1] + ["--cache-only", normal[-1]]
        stdout = os.fsencode(prefix) + b"\n"

        # Use the actual Python producer as an oracle, with fetch disabled.
        shutil.copytree(real_prefix, prefix)
        legacy_command = [
            sys.executable, "-B", "-c",
            "import runpy, sys; from pathlib import Path\n"
            "def fail(*args): raise AssertionError('attempted legacy fetch')\n"
            "module = runpy.run_path(sys.argv[1]); main = module['main']\n"
            "main.__globals__.update(fetch=fail); main()\n",
            str(workspace / PRODUCER),
        ]
        expect(legacy_command, env, 0, stdout)
        expect(normal, env, 0, stdout)
        expect(offline, env, 0, stdout)
        sdk_dir = Path(settings[1]).parent
        sdk_alias = sdk_dir / f"MacOSX{settings[0]}.sdk"
        assert sdk_alias.is_symlink(), sdk_alias
        assert sdk_alias.resolve() == Path(settings[1]).resolve()
        alias_env = dict(env, SDKROOT=str(sdk_alias))
        assert expected_key(tool_settings(alias_env)) == key
        expect(legacy_command, alias_env, 0, stdout)
        expect(normal, alias_env, 0, stdout)
        assert snapshot(prefix) == original
        assert not marker.exists()
        print("PASS warm wrapper, exact legacy stdout/key/artifacts and versioned SDK alias")

        # Verify the real cache directly without running the producer or creating a prefix.
        binary = owned / "cache"
        subprocess.run(
            ["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-O2", "-Wall",
             "-Wextra", "-Werror", f"-I{native / 'include'}", str(ROOT / SELECTOR),
             str(native / "lib/libjson-c.a"), "-framework", "CoreFoundation",
             "-o", str(binary)],
            env=env, check=True,
        )
        real_root = real_prefix.parents[2]
        expect([str(binary), str(real_root), *settings], env, 0, os.fsencode(real_prefix) + b"\n")
        # Exercise escaping and non-ASCII SDK and toolchain paths with Python as the oracle.
        unusual_sdk = owned / "SDK é🌿"
        unusual_sdk.mkdir()
        unusual = (settings[0], f"\u3000{unusual_sdk}\u200a", '/tool/"é"\\clang',
                   "\u205fcompiler\t\x7f\u2028ignored", "cmake 💻\nignored")
        unusual_key = expected_key(unusual)
        unusual_prefix = base / prefix_name(unusual_key)
        shutil.copytree(real_prefix, unusual_prefix)
        write_manifest(unusual_prefix, lambda manifest: manifest.update(key=unusual_key))
        expect([str(binary), str(workspace), *unusual], env, 0, os.fsencode(unusual_prefix) + b"\n")
        print("PASS real read-only prefix and Python-compatible non-ASCII key")

        # Alter one input at a time with the original prefix still installed.
        for index, value in enumerate(("0", str(unusual_sdk), "/other/clang", "other", "other")):
            changed = list(settings)
            changed[index] = value
            expect([str(binary), str(workspace), *changed], env, 3, diagnostic=b"PCRE2 cache missing")
        for relative in (PIN, PRODUCER):
            path = workspace / relative
            path.write_bytes(path.read_bytes() + b"\n")
            expect(offline, env, 3, diagnostic=b"PCRE2 cache missing")
            shutil.copyfile(ROOT / relative, path)
        (workspace / PIN).write_bytes(b"{")
        expect(normal, env, 2, diagnostic=b"Invalid PCRE2 pin")
        shutil.copyfile(ROOT / PIN, workspace / PIN)
        assert not marker.exists()
        print("PASS exact cache misses on changed SDK, compiler, CMake, pin and producer")

        wrong_key = lambda m: m["key"].update(compiler="different")
        wrong_pin = lambda m: m["pin"].update(sha256="0" * 64)
        wrong_path = lambda m: m["artifacts"][0].update(path="../LICENSE")
        cases = {
            "malformed manifest": lambda p: (p / "manifest.json").write_text("{"),
            "trailing JSON junk": lambda p: (p / "manifest.json").write_text("{} {}"),
            "NUL in key": lambda p: (p / "manifest.json").write_bytes(
                (p / "manifest.json").read_bytes().replace(b'"key"', b'"key\\u0000hidden"', 1)
            ),
            "wrong key": lambda p: write_manifest(p, wrong_key),
            "wrong recorded pin": lambda p: write_manifest(p, wrong_pin),
            "outside artifact record": lambda p: write_manifest(p, wrong_path),
            "missing artifact record": lambda p: write_manifest(p, lambda m: m["artifacts"].pop()),
            "reordered records": lambda p: write_manifest(p, lambda m: m["artifacts"].reverse()),
            "extra file": lambda p: (p / "unexpected").touch(),
            "extra directory": lambda p: (p / "include" / "unexpected").mkdir(),
            "missing archive": lambda p: (p / ARTIFACTS[2]).unlink(),
            "linked include": lambda p: replace_alias(p / "include", real_prefix / "include"),
            "linked lib": lambda p: replace_alias(p / "lib", real_prefix / "lib"),
            "linked manifest": lambda p: replace_alias(p / "manifest.json", real_prefix / "manifest.json"),
        }
        for artifact in ARTIFACTS:
            cases[f"changed {artifact}"] = lambda p, a=artifact: (p / a).write_bytes(b"corrupt")
            cases[f"linked {artifact}"] = lambda p, a=artifact: replace_alias(p / a, real_prefix / a)

        for label, mutate in cases.items():
            shutil.rmtree(prefix)
            shutil.copytree(real_prefix, prefix)
            mutate(prefix)
            expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
            assert not marker.exists()
            print("PASS rejected", label)

        shutil.rmtree(prefix)
        prefix.symlink_to(real_prefix, target_is_directory=True)
        expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
        prefix.unlink()
        prefix.symlink_to(owned / "absent", target_is_directory=True)
        expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
        prefix.unlink()
        prefix.touch()
        expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
        prefix.unlink()
        shutil.copytree(real_prefix, prefix)
        casing = base / "upper"
        prefix.rename(casing)
        casing.rename(prefix.with_name(prefix.name.upper()))
        if prefix.exists():
            expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
            print("PASS rejected case alias")
        shutil.rmtree(prefix.with_name(prefix.name.upper()))

        shutil.copytree(real_prefix, prefix)
        (prefix / "LICENSE").unlink()
        os.mkfifo(prefix / "LICENSE")
        expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
        shutil.rmtree(prefix)
        assert not marker.exists()
        print("PASS rejected linked, dangling and regular-file prefixes and FIFO artifact")

        relocated_base = base.with_name("relocated")
        base.rename(relocated_base)
        base.symlink_to(relocated_base, target_is_directory=True)
        expect(normal, env, 2, diagnostic=b"PCRE2 cache invalid")
        base.unlink()
        relocated_base.rename(base)
        assert not marker.exists()
        print("PASS rejected linked native dependency cache root")

        # An adjacent valid-looking prefix cannot satisfy the exact key.
        shutil.copytree(real_prefix, base / f"{prefix.name}-other")
        expect(offline, env, 3, diagnostic=b"PCRE2 cache missing")
        assert not marker.exists()
        expect(normal, env, 17)
        expect(normal, dict(env, FIXTURE_MODE="empty"), 3, diagnostic=b"PCRE2 cache missing")
        expect(normal, dict(env, FIXTURE_MODE="corrupt"), 2, diagnostic=b"PCRE2 cache invalid")
        shutil.rmtree(prefix)
        expect(normal, dict(env, FIXTURE_MODE="valid"), 0, stdout)
        assert marker.read_text().splitlines() == ["invoked"] * 4
        assert snapshot(prefix) == original
        assert not list(tmp.iterdir()), "wrapper left scratch outputs"
        print("PASS genuine miss, producer exit/missing/corrupt/valid and unchecked stdout suppression")

        smoke = owned / "match.c"
        smoke.write_text(
            '#define PCRE2_CODE_UNIT_WIDTH 8\n'
            '#include <pcre2.h>\n'
            'int main(void) {\n'
            '    int error; PCRE2_SIZE offset;\n'
            '    pcre2_code *code = pcre2_compile((PCRE2_SPTR)"(*CRLF)(?m)^é$", '
            'PCRE2_ZERO_TERMINATED, PCRE2_UTF, &error, &offset, 0);\n'
            '    if (!code) return 1;\n'
            '    pcre2_match_data *data = pcre2_match_data_create_from_pattern(code, 0);\n'
            '    int matched = data && pcre2_match(code, (PCRE2_SPTR)"x\\r\\né\\r\\ny", '
            '8, 0, 0, data, 0) == 1;\n'
            '    pcre2_match_data_free(data);\n'
            '    pcre2_code_free(code);\n'
            '    return matched ? 0 : 2;\n'
            '}\n'
        )
        built = owned / "match"
        subprocess.run(
            ["xcrun", "clang", "-std=c11", "-mmacosx-version-min=26.0",
             f"-I{prefix / 'include'}", str(smoke), str(prefix / ARTIFACTS[2]),
             "-o", str(built)],
            env=env, check=True,
        )
        expect([str(built)], env, 0)
        linked = output("otool", "-L", str(built), env=env).splitlines()[1:]
        assert linked and all("libpcre2" not in line for line in linked), linked
        print("PASS selected static PCRE2 header and archive link and match UTF-8 with CRLF")
    assert snapshot(real_prefix) == original
    print("PASS real cache hashes unchanged and temporary fixture removed")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(strict=True))
