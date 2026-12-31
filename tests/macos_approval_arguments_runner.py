#!/usr/bin/env python3
"""Headless AppKit checks compiled with the exact production argument renderer."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import resource
import subprocess
import sys
import tarfile
import uuid
from macos_language_support import language_bridge

CASES = ("patch", "edit-alias", "write", "exec", "shell", "generic",
         "secrets", "malformed", "headers", "key-collision", "layout")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=CASES, action="append")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("This is a macOS-only AppKit test; no other platform is supported")
    root = Path(__file__).resolve().parents[1]
    report = root / "reports/macos-approval-arguments-20261203"
    stage = Path((report / "stage.path").read_text().strip()).resolve() / "tests"
    if not stage.is_relative_to(root / "build/desktop"):
        parser.error("stage.path must name the parent's owned build/desktop stage")
    production = root / "dunlin-copilot/macos/Sources/DunlinApp/Agent/ApprovalArgumentsView.swift"
    test = root / "tests/macos_approval_arguments.swift"
    if not production.is_file():
        parser.error("Waiting for the parent's production ApprovalArgumentsView.swift; nothing compiled")
    tag = "tests-" + datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + uuid.uuid4().hex[:6]
    work = stage / tag
    work.mkdir(parents=True)
    for directory in ("inputs", "home", "tmp"):
        (work / directory).mkdir()
    module_cache = stage / "module-cache"
    module_cache.mkdir(exist_ok=True)
    digest = lambda data: hashlib.sha256(data).hexdigest()
    sources = [production, test, Path(__file__).resolve()]
    inputs = {}
    for source in sources:
        raw = source.read_bytes()
        inputs[str(source.relative_to(root))] = digest(raw)
        (work / "inputs" / source.name).write_bytes(raw)
    env = os.environ.copy()
    env.update(HOME=str(work / "home"), TMPDIR=str(work / "tmp"),
               CLANG_MODULE_CACHE_PATH=str(module_cache),
               SWIFT_MODULECACHE_PATH=str(module_cache))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    runs = []

    def run(label, command, timeout):
        log = report / (tag + "-" + label + ".log")
        with log.open("x") as output:
            output.write(json.dumps({"command": command, "cwd": str(root),
                                     "environment": {key: env[key] for key in
                                         ("HOME", "TMPDIR", "CLANG_MODULE_CACHE_PATH", "SWIFT_MODULECACHE_PATH")}}) + "\n")
            output.flush()
            try:
                result = subprocess.run(command, cwd=root, env=env, stdout=output,
                                        stderr=subprocess.STDOUT, timeout=timeout)
                code = result.returncode
            except subprocess.TimeoutExpired:
                output.write("\nFAIL runner timeout after %s seconds\n" % timeout)
                code = 124
        runs.append(dict(label=label, command=command, exit=code,
                         log=str(log.relative_to(root)), sha256=digest(log.read_bytes())))
        print(label, "exit", code, flush=True)
        return code

    compiler = subprocess.run(["swiftc", "--version"], capture_output=True, text=True)
    executable = work / "ApprovalArgumentsTests"
    command = ["swiftc", "-swift-version", "5", "-parse-as-library", "-framework", "AppKit",
               "-module-cache-path", str(module_cache),
               *map(str, language_bridge(work)), str(production), str(test), "-o", str(executable)]
    if run("compile", command, 180) == 0:
        for case in args.case or CASES:
            run(case, [str(executable), case], 45)
    drift = [name for name, sha in inputs.items() if digest((root / name).read_bytes()) != sha]
    passed = not drift and len(runs) == 1 + len(args.case or CASES) and all(row["exit"] == 0 for row in runs)
    result = dict(status="pass" if passed else "fail", scope="Headless AppKit production-view checks; no window, app bundle, CUA, model, tool dispatch or user data",
                  platform=platform.platform(), compiler=compiler.stdout + compiler.stderr,
                  inputs=inputs, source_drift=drift, runs=runs,
                  executable_sha256=digest(executable.read_bytes()) if executable.exists() else None,
                  retained_stage=str(work), cleanup="Parent owns final task-stage cleanup after archive verification; module cache is disposable")
    result_path = report / (tag + "-results.json")
    result_path.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    files = [*sorted((work / "inputs").iterdir()), result_path,
             *[root / row["log"] for row in runs]]
    if executable.exists():
        files.append(executable)
    members = {str(path.relative_to(root)): path.read_bytes() for path in files}
    archive = report / (tag + ".tar.gz")
    with tarfile.open(archive, "x:gz") as packed:
        for path in files:
            packed.add(path, arcname=str(path.relative_to(root)), recursive=False)
    with tarfile.open(archive, "r:gz") as packed:
        assert {entry.name for entry in packed.getmembers()} == set(members)
        for name, raw in members.items():
            assert packed.extractfile(name).read() == raw
    manifest = dict(archive=str(archive.relative_to(root)), sha256=digest(archive.read_bytes()),
                    byte_readback_verified=True,
                    members={name: dict(sha256=digest(raw), bytes=len(raw)) for name, raw in members.items()})
    manifest_path = report / (tag + "-manifest.json")
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    print(result_path)
    print(manifest_path)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
