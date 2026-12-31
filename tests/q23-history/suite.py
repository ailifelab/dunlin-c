"""隔离的 macOS 双端复验。输入或输出变动不能充当原候选的结果。"""
import hashlib
import json
import os
import platform
import shlex
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

root = Path(__file__).resolve().parents[2]
work = root / ".tmp/q23-history"
report = root / "reports/q23/history"
tests = root / "tests/q23-history"
app = Path(os.environ["APP"])
cli = app / "Contents/MacOS/dunlin"
sdk = root / "build/q22-h/libdunlin-test.dylib"
package = os.environ.get("Q23_PACKAGE", "")
packages={"mac2":("sdk3","q23-c"),"mac3":("sdk5","q23-e")}
assert not package or package in packages
sdk_tag = ""
if package:
    sdk_tag, library_dir = packages[package]
    work = work/package
    sdk = root/"build"/library_dir/"libdunlin-test.dylib"
dylib = app / "Contents/MacOS/Dunlin Copilot.debug.dylib"
helper = app / "Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
assert platform.system() == "Darwin" and platform.machine() == "arm64" and __debug__
assert root == Path.cwd() and Path(os.environ["HOME"]) == work / "home"
assert Path(os.environ["TMPDIR"]) == work / "tmp" and work == work.resolve()
assert str(cli) == os.environ["CLI"] and app.parent.name == "Debug"
os.umask(0o077)

def sha(p):
    with open(p, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def relative(p):
    return str(Path(p).relative_to(root)) if Path(p).is_relative_to(root) else str(p)

def record(target, value):
    with target.open("x") as f:
        json.dump(value, f, indent=2, ensure_ascii=False)
        f.write("\n")

def now():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")

pins = []
if package:
    lead = root/"reports/q23/lead"
    pins = [lead/(package+".ready"),lead/(sdk_tag+".ready"),lead/(package+"-before.json"),lead/(package+"-after.json")]
    # 只接受主线已就绪的五个产物。不能把其他成员同步编辑的测试当作产物输入。
    for marker, parent, files in [(pins[0],app/"Contents",[cli,helper,dylib,app/"Contents/MacOS/Dunlin Copilot"]),
                                  (pins[1],root,[sdk])]:
        entries = marker.read_text().splitlines()
        for path in files:
            assert sha(path)+"  "+str(path.relative_to(parent)) in entries, path
    early,late=[json.loads(p.read_text()) for p in pins[2:]]
    for name in ("desktop/desktop.c", "desktop/index_control.c", "dunlin-command/src/desktop_history.inc"):
        assert early[name]==late[name]==sha(root/name),name

def main():
    tag, mode, *other = sys.argv[1:]
    assert tag.isascii() and tag.isalnum()
    out = report / tag
    out.mkdir(mode=0o700)
    assert out == out.resolve()
    paths = [*pins,cli, helper, sdk, app/"Contents/MacOS/Dunlin Copilot", dylib, Path(__file__).resolve(),
             *[root / "tests" / (file+".py") for file in ("cli_desktop_history", "cli_desktop_history_waiting",
               "cli_desktop_controls", "desktop_fixture_sqlite", "desktop_our_free_model", "desktop_skill_draft_management",
               "desktop_catalog_native_fixture")], *sorted((root/"tests/q22-recovery").glob("*.py"))]
    def runpy(name, src, args=(), minimum=1):
        return name, [sys.executable, "-Bu", str(src), str(cli), str(sdk), *args], minimum
    if mode == "core":
        jobs = [runpy("history", "tests/cli_desktop_history.py", minimum=54),
                runpy("waiting", "tests/cli_desktop_history_waiting.py", minimum=6)]
        jobs += [runpy(case, "tests/q22-recovery/"+case+".py", minimum=count) for case, count in (
            ("recovery", 1), ("guards", 35), ("details", 3), ("cold", 2), ("stream", 4), ("boundary", 2))]
    elif mode == "timeout":
        jobs = [runpy(mode, "tests/cli_desktop_history.py", ["review_timeout"], 2)]
    elif mode == "dual":
        host = work / other[0] / "host"
        if package:
            result = json.loads((report/other[0]/"result.json").read_text())
            assert result["host"]==sha(host) and not result["drift"] and result["exit_code"]==0
            built = json.loads((report/other[0]/"inputs.json").read_text())["inputs"]
            for src in (cli,dylib,helper,sdk,*tests.glob("*.swift")):
                assert built[relative(src)]==sha(src),src
            for src in (*tests.glob("*.py"),*tests.glob("*.swift")):
                with (out/src.name).open("xb") as saved:saved.write(src.read_bytes())
        paths += [host, *sorted(tests.glob("*.py")), *sorted(tests.glob("*.swift"))]
        jobs = [runpy(group, "tests/q23-history/dual.py", [str(host), group]) for group in other[1:]]
    else:
        raise ValueError(mode)
    if package=="mac3" and mode!="dual":
        with (out/"suite.py").open("xb") as saved:saved.write(Path(__file__).read_bytes())
    paths = list(dict.fromkeys(paths))
    def hashes():
        return {relative(p): sha(p) for p in paths}
    before = hashes()
    record(out/"inputs.json", dict(started=now(), inputs=before, platform=platform.platform(),
           python=platform.python_version(), argv=sys.argv, home=relative(work/"home"), tmp=relative(work/"tmp")))
    rows = []
    for name, command, minimum in jobs:
        log = out / (name + ".log")
        start = time.monotonic()
        print("RUN", name, now(), flush=True)
        with log.open("xb") as stream:
            try:
                status = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=stream,
                        stderr=subprocess.STDOUT, timeout=260, check=False).returncode
            except subprocess.TimeoutExpired:
                status = 124
        body = log.read_text(errors="replace")
        count = sum(x.startswith("PASS ") for x in body.splitlines())
        ok = not status and count >= minimum and "BLOCKED" not in body and "Traceback" not in body
        if name == "waiting":
            ok &= body.count("PASS interrupted proposal individually denied on resume") == 3
        if name == "history":
            ok &= (body.count("PASS permissions ") == 18 and
                   body.count("PASS interrupted batch retained") == 3 and "runtime override supported True" in body)
        rows.append(dict(id=name, command=shlex.join(command), observed_at=now(), seconds=round(time.monotonic()-start,3),
                    exit_code=status, passed=ok, pass_lines=count, log=relative(log), sha256=sha(log)))
        print(name, status, "pass_lines", count, "accepted", ok, flush=True)
    after = hashes()
    record(out/"observations.json", dict(jobs=rows, unchanged=before == after,
           drift={k:v for k,v in after.items() if before[k]!=v}))
    assert rows and before == after and all(j["passed"] for j in rows)

if __name__ == "__main__":
    main()
