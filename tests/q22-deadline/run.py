"""macOS 离线总限复验。每个场景使用独立进程、数据根和回环端口。"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile
import traceback

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from checks import matrix, timings, check_clock, check_disk, check_flow, check_front, check_trace
from drive import Meter, drive, sha

SCRATCH = ROOT / ".tmp/q22-deadline"
REPORTS = ROOT / "reports/q22/deadline"
OLD = ROOT / "build/q21-fx11/libdunlin-test.dylib"
PROBE = ROOT / "tests/q22-timeout/storage_probe.c"


def now():
    return datetime.now(timezone.utc).isoformat()


def write(path, obj):
    with path.open("x") as stream:
        json.dump(obj, stream, indent=2, ensure_ascii=False)
        stream.write("\n")


def env(folder):
    paths = dict(HOME="home", TMPDIR="tmp", XDG_STATE_HOME="xdg-state", XDG_CONFIG_HOME="config",
                 XDG_CACHE_HOME="cache", XDG_DATA_HOME="data", CLANG_MODULE_CACHE_PATH="modules")
    for value in paths.values():
        (folder / value).mkdir(mode=0o700)
    return dict({key: str(folder / value) for key, value in paths.items()},
                PATH="/usr/bin:/bin:/usr/sbin:/sbin", NO_PROXY="127.0.0.1", no_proxy="127.0.0.1",
                SQLITE_TMPDIR=str(folder / "tmp"), CFFIXED_USER_HOME=str(folder / "home"), LC_ALL="en_US.UTF-8")


def one(name, lib, probe, folder, out):
    spec = matrix()[name]
    meter = Meter(Path(probe), Path(lib))
    log, raw = drive(meter, Path(folder), Path(out), spec)
    timer = timings(Path(out) / "storage.csv")
    checks = {}
    for test, args in [(check_clock, (timer,)), (check_flow, ()), (check_disk, (raw,)),
                       (check_trace, (raw, meter.sdk, Path(folder) / "state")), (check_front, (raw,))]:
        try:
            test(log, *args)
            checks[test.__name__] = "pass"
        except Exception:
            checks[test.__name__] = "fail"
            traceback.print_exc()
    data = log["snapshots"][0]
    events = log["events"]
    start = next((e["us"] for e in events if e["kind"] == "turn.start"), 0)
    end = next((e["us"] for e in events if e["kind"] == "turn.end"), 0)
    summary = dict(spec=spec, status=log["result"]["status"], detail=log["result"]["text"],
                   reason=next((row.get("timeoutReason") for row in data["outcomes"]), None),
                   elapsedMs=round(log["elapsedUs"]/1000), startMs=round(start/1000), turnMs=round((end-start)/1000),
                   http=len(log["requests"]), phases=[row["phase"] for row in log["requests"]],
                   readIds=[e["value"] for e in events if e["kind"] == "tool.post_execute"],
                   stages=[r["stage"] for r in data["records"]], approvals=len(log["approvals"]),
                   grants=data["grants"], reopened=len(log["snapshots"])-1, storage=timer, checks=checks)
    write(Path(out) / "checks.json", summary)
    print(json.dumps(summary, ensure_ascii=False), flush=True)
    return int("fail" in checks.values())


def digests(inputs):
    return {os.path.relpath(path, ROOT): sha(path.read_bytes()) for path in inputs}


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path, nargs="?", default=OLD)
    parser.add_argument("--run", default=datetime.now(timezone.utc).strftime("run-%Y%m%dT%H%M%S%fZ"))
    parser.add_argument("--case", action="append", choices=matrix())
    args = parser.parse_args()
    if not re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9._-]*", args.run):
        parser.error("请用单个目录名保存本次复验。")
    lib = args.sdk.resolve(strict=True)
    selected = args.case or list(matrix())
    if len(set(selected)) != len(selected):
        parser.error("场景不能重复。")
    SCRATCH.mkdir(parents=True, exist_ok=True)
    out = REPORTS / args.run
    out.mkdir(parents=True, mode=0o700)
    print(out, flush=True)
    inputs = [lib, PROBE, PROBE.with_name("observe.py"), *sorted(HERE.glob("*.py"))]
    inputs += [ROOT / ("tests/" + name + ".py") for name in (
        "desktop_context_summary_timeout", "desktop_provider_context_recovery", "desktop_plan_review",
        "desktop_skill_draft_management", "desktop_catalog_native_fixture", "desktop_fixture_sqlite")]
    before = digests(inputs)
    summary = {}
    with tempfile.TemporaryDirectory(dir=SCRATCH) as temp:
        owned = Path(temp)
        probe = owned / "probe.dylib"
        compile_cmd = ["/usr/bin/clang", "-std=c11", "-dynamiclib", "-Wall", "-Wextra", "-Werror",
                       str(PROBE), "-lsqlite3", "-o", str(probe)]
        setup = env(owned)
        with (out / "compile.log").open("x") as stream:
            subprocess.run(["/usr/bin/clang", "--version"], env=setup, stdout=stream,
                           stderr=subprocess.STDOUT, check=True)
            subprocess.run(compile_cmd, env=setup, cwd=owned, stdout=stream, stderr=subprocess.STDOUT, check=True)
        info = dict(started=now(), platform=platform.platform(), machine=platform.machine(), python=sys.version,
                    entry=[sys.executable, "-IB", *sys.argv], cwd=os.getcwd(), inputs=before, cases=selected,
                    probeSHA256=sha(probe.read_bytes()), compile=compile_cmd)
        write(out / "inputs.json", info)
        for name in selected:
            dest = out / name
            dest.mkdir(mode=0o700)
            with tempfile.TemporaryDirectory(dir=owned) as folder:
                cmd = [sys.executable, "-IB", str(Path(__file__).resolve()), "--worker", name, str(lib),
                       str(probe), folder, str(dest)]
                with (dest / "run.log").open("x") as log:
                    try:
                        code = subprocess.run(cmd, cwd=folder, env=env(Path(folder)),
                                              stdout=log, stderr=subprocess.STDOUT, timeout=75).returncode
                    except subprocess.TimeoutExpired:
                        traceback.print_exc(file=log)
                        code = 124
            result = dest / "checks.json"
            row = json.loads(result.read_text()) if result.exists() else {}
            status = "pass" if code == 0 and row else "fail" if row else "unverified"
            summary[name] = dict(exit_code=code, observed_at=now(), verdict=status, **row)
            print(name, status, row.get("status"), "HTTP", row.get("http"), "reads", len(row.get("readIds", [])),
                  row.get("reason"), row.get("elapsedMs"), flush=True)
    stable = before == digests(inputs)
    code = int(not stable or any(row["verdict"] != "pass" for row in summary.values()))
    write(out / "summary.json", dict(finished=now(), inputsUnchanged=stable, exit_code=code, cases=summary))
    files = sorted(path for path in out.rglob("*") if path.is_file())
    with (out / "SHA256SUMS").open("x") as stream:
        for path in files:
            stream.write(f"{sha(path.read_bytes())}  {path.relative_to(out)}\n")
    return code


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("仅在 macOS 且启用断言时运行。")
    os.umask(0o077)
    if sys.argv[1:2] == ["--worker"]:
        sys.exit(one(*sys.argv[2:]))
    sys.exit(run())
