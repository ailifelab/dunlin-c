#!/usr/bin/env python3
"""Owned macOS production-envelope host; no App/SDK/network/model/vault use.

--build and --report must be caller-owned locations. Default closes the build
stage after exact source/host/archive verification. --retain-build is explicit
coordination for a subsequent owned run/review, recorded with cleanup condition.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
OWNED = ["include/dunlin/target_meter.h", "modules/context/target_meter.c",
         "tests/target_meter.c", "tests/target_meter_host.cpp",
         "desktop/target_envelope.h", "desktop/target_envelope.c",
         "tests/desktop_target_envelope.c", "tests/desktop_target_envelope.py"]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", required=True, type=Path)
    p.add_argument("--report", required=True, type=Path)
    p.add_argument("--sanitize", action="store_true")
    p.add_argument("--retain-build", action="store_true")
    args = p.parse_args()
    if platform.system() != "Darwin":
        p.error("collector host currently supports native macOS only")
    build, report = args.build.resolve(), args.report.resolve()
    if build == report or build in report.parents or report in build.parents:
        p.error("report and disposable build must be separate trees")
    if build.exists() and (not (build / "OWNER").is_file() or
                           "W5" not in (build / "OWNER").read_text()):
        p.error("existing build is not explicitly W5-owned")
    report.mkdir(parents=True, exist_ok=False)
    build.mkdir(parents=True, exist_ok=True, mode=0o700)
    (build / "OWNER").write_text("W5 target envelope host; archive/reference closure before cleanup.\n")
    for name in ("home", "tmp", "scratch"):
        (build / name).mkdir(exist_ok=True, mode=0o700)
    inputs = sorted(set([p for parent in ("dunlin-compact", "include/dunlin")
                         for p in (ROOT / parent).rglob("*")
                         if p.is_file() and p.suffix in (".h", ".c")] +
                        [ROOT / x for x in OWNED] +
                        [ROOT / "modules/context/budget.c", ROOT / "modules/content/hash.c",
                         ROOT / "modules/tool_batch/scheduler.c", ROOT / "Makefile"]))
    snapshot = {str(p.relative_to(ROOT)): sha(p) for p in inputs}
    manifest = dict(owner="W5 target envelope", environment=platform.platform(),
                    observed_at=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                    inputs=snapshot, commands=[], disk_before=shutil.disk_usage(build)._asdict(),
                    sanitize=args.sanitize, result="unverified", build=str(build),
                    limits="Production model-only capture and injected meter tests; not real-model/tokenizer/native acceptance. No canonical SDK dependency. json-c/system libraries not sanitizer-instrumented; Apple leak detection disabled.")
    (report / "source-inputs.json").write_text(json.dumps(snapshot, indent=2) + "\n")
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin",
               HOME=str(build / "home"), TMPDIR=str(build / "tmp"),
               LC_ALL="C.UTF-8", ASAN_OPTIONS="detect_leaks=0")
    if os.environ.get("DEVELOPER_DIR"):
        env["DEVELOPER_DIR"] = os.environ["DEVELOPER_DIR"]
    if os.environ.get("SDKROOT"):
        env["SDKROOT"] = os.environ["SDKROOT"]
    flags = "-O1 -g -std=c11 -Wall -Wextra -Wpedantic -UNDEBUG"
    if args.sanitize:
        flags += " -fsanitize=address,undefined -fno-omit-frame-pointer"
    core = build / ("core-sanitize" if args.sanitize else "core")
    def run(name, command):
        child = subprocess.run(command, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
        (report / (name + ".log")).write_text(child.stdout or "(no output; exit %d)\n" % child.returncode)
        manifest["commands"].append(dict(command=command, exit_code=child.returncode))
        if child.returncode:
            raise RuntimeError(name + " exited " + str(child.returncode))
    result = 1
    try:
        source_archive = report / "source-start.tar.gz"
        with tarfile.open(source_archive, "w:gz") as out:
            for path in inputs:
                out.add(path, arcname=str(path.relative_to(ROOT)), recursive=False)
        with tarfile.open(source_archive) as saved:
            for name, expected in snapshot.items():
                if hashlib.sha256(saved.extractfile(name).read()).hexdigest() != expected:
                    raise RuntimeError("source changed before build: " + name)
        manifest["source_archive"] = dict(path=str(source_archive), sha256=sha(source_archive))
        run("core-build", ["make", "-j4", "-B", "BUILD=" + str(core), "CFLAGS=" + flags,
                           str(core / "libdunlin.a"), str(core / "libdunlin-kernel.a")])
        common = ["clang", *flags.split(), "-Werror", "-Iinclude", "-I/opt/homebrew/opt/json-c/include"]
        libs = [str(core / "libdunlin.a"), str(core / "libdunlin-kernel.a"),
                "/opt/homebrew/opt/json-c/lib/libjson-c.a", "-lcurl", "-lm",
                "-framework", "Security", "-framework", "CoreFoundation"]
        suffix = "-sanitize" if args.sanitize else "-normal"
        for fault in (False, True):
            name = "envelope" + ("-fault" if fault else "") + suffix
            sources = ["tests/desktop_target_envelope.c", "modules/context/target_meter.c",
                       "modules/context/budget.c", "modules/content/hash.c"]
            definitions = ["-DDC_TARGET_ENVELOPE_INTERNAL_TEST", "-DDC_TARGET_ENVELOPE_FAULTS"] if fault else []
            if not fault:
                sources.append("desktop/target_envelope.c")
            run(name + "-compile", [*common, *definitions, *sources, *libs, "-o", str(build / name)])
            run(name, [str(build / name), str(build / "scratch")])
            run(name + "-stream", [str(build / name), str(build / "scratch"), "--stream"])
            if fault:
                for site in range(1, 4):
                    run(name + "-source-ref-" + str(site),
                        [str(build / name), str(build / "scratch"), "--source-ref-add=" + str(site)])
                run(name + "-null-schema", [str(build / name), str(build / "scratch"), "--null-schema"])
        manifest["result"] = "pass"
        result = 0
    except (OSError, RuntimeError) as error:
        manifest["result"] = "fail"
        manifest["error"] = str(error)
    finally:
        drift = [name for name, value in snapshot.items()
                 if not (ROOT / name).is_file() or sha(ROOT / name) != value]
        manifest["source_drift"] = drift
        if drift or any((build / "scratch").iterdir()):
            manifest["result"] = "fail"
            result = 1
        # Preserve original source bytes, compiled hosts and actual core archives;
        # omit object/dependency/cache trees. No credentials/user data are inputs.
        artifacts = [p for p in build.glob("envelope*") if p.is_file()] + [
            p for sub in ("core", "core-sanitize") for p in (build / sub).glob("*.a")]
        # A failed host can leave its exact public config/work inputs. Preserve
        # them before cleanup, rather than recreating a prior failure's inputs.
        artifacts += [p for p in (build / "scratch").rglob("*") if p.is_file()]
        artifacts.append(build / "OWNER")
        archive = report / "artifacts.tar.gz"
        members = []
        with tarfile.open(archive, "w:gz") as out:
            for path in artifacts:
                name = "build/" + str(path.relative_to(build))
                out.add(path, arcname=name, recursive=False)
                members.append(dict(path=str(path), member=name, sha256=sha(path)))
        with tarfile.open(archive) as saved:
            for item in members:
                assert hashlib.sha256(saved.extractfile(item["member"]).read()).hexdigest() == item["sha256"]
        manifest["archive"] = dict(path=str(archive), sha256=sha(archive), members=members)
        if args.retain_build:
            manifest["retained_build"] = dict(owner="W5", reason="explicit subsequent owned run/parent review",
                                              cleanup_condition="outer task archive/member/reference closure, then remove build")
        else:
            shutil.rmtree(build)
            manifest["removed_build"] = str(build)
        manifest["disk_after"] = shutil.disk_usage(report)._asdict()
        (report / "result.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
