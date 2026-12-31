#!/usr/bin/env python3
"""One owned independent signed C host; actual Node/helper, no model or UI."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import subprocess

p = argparse.ArgumentParser()
p.add_argument("stage", type=Path)
p.add_argument("report", type=Path)
p.add_argument("--work-name", default="native-probe-states")
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
stage, report = a.stage.resolve(), a.report.resolve()
assert stage.parent == root / "build/desktop" and (stage / "OWNER").is_file()
assert a.work_name and Path(a.work_name).name == a.work_name and a.work_name not in (".", "..")
work = stage / a.work_name
work.mkdir(mode=0o700)
report.mkdir(parents=True, exist_ok=True)
app = work / "Independent Executor.app"
binary = app / "Contents/MacOS/Executor"
binary.parent.mkdir(parents=True)
(app / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier="org.dunlin.desktop.acceptance", CFBundleExecutable="Executor",
    CFBundleName="Independent Executor", CFBundlePackageType="APPL", LSBackgroundOnly=True)))
from os import getuid
from pwd import getpwuid
normal = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app")
helper = app / "Contents/Helpers/Dunlin Project Command.app"
shutil.copytree(normal / "Contents/Helpers/Dunlin Project Command.app", helper)
sdk, deps = root / "build/desktop/xcode-Debug", root / "build/native-deps"
archives = [sdk / name for name in ("libdunlin-desktop.a", "libdunlin.a", "libdunlin-kernel.a")]
libraries = [deps / "macos26/lib/libjson-c.a", deps / "media-current/lib/libcurl.a",
             deps / "macos26/lib/libssl.a", deps / "macos26/lib/libcrypto.a"]
source = root / "tests/macos_executor_probes_native.c"
inputs = [source, Path(__file__), *archives, *libraries,
          *[f for f in helper.rglob("*") if f.is_file()]]
digest = lambda f: hashlib.sha256(f.read_bytes()).hexdigest()
hashes = {str(f): digest(f) for f in inputs}
runs = []


def run(label, command):
    log = report / (label + ".log")
    with log.open("x") as output:
        output.write(json.dumps(command) + "\n")
        output.flush()
        try:
            code = subprocess.run(command, cwd=root, stdout=output,
                                  stderr=subprocess.STDOUT, timeout=90).returncode
        except subprocess.TimeoutExpired:
            code = 124
    runs.append(dict(label=label, command=command, exit_code=code,
                     log=str(log.relative_to(root)), sha256=digest(log)))
    (report / "runs.json").write_text(json.dumps(runs, indent=2) + "\n")
    print(label, code, flush=True)
    assert code == 0, log


command = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Iinclude", "-Idesktop",
           "-I" + str(deps / "macos26/include"), str(source),
           "-Wl,-force_load," + str(archives[0]), *map(str, archives[1:]), *map(str, libraries),
           *[v for name in ("Foundation", "LocalAuthentication", "Security", "CoreFoundation",
                            "SystemConfiguration", "CoreServices", "ImageIO", "CoreGraphics")
             for v in ("-framework", name)],
           "-lsqlite3", "-lxml2", "-liconv", "-lz", "-ledit", "-o", str(binary)]
run("build", command)
for state in ("local", "guest", "absent"):
    if state == "absent":
        # Preserve bytes until the parent evidence closure; never alter the
        # canonical App or substitute a fake helper for the absent state.
        helper.rename(work / "held-authenticated-helper.app")
    run("sign-" + state, ["codesign", "--force", "--sign", "-", "--options", "runtime", str(app)])
    run("verify-" + state, ["codesign", "--verify", "--strict", "--deep", str(app)])
    data, project, template = (work / (state + "-" + x) for x in ("data", "project", "template"))
    for directory in (data, project, template):
        directory.mkdir(mode=0o700)
    (project / "x.js").write_text('const value = "中文";\n')
    before = digest(project / "x.js")
    # This exercises actual configured-store admission, not a booted macOS VM.
    (template / "installed").write_text("Owned admission-only template; no VM service or guest boot\n")
    run("run-" + state, [str(binary), state, str(data), str(project), str(template)])
    assert digest(project / "x.js") == before
    assert sorted(x.name for x in project.iterdir()) == ["x.js"]

drift = [name for name, sha in hashes.items()
         if Path(name).exists() and digest(Path(name)) != sha]
assert not drift
(report / "result.json").write_text(json.dumps(dict(
    exit_code=0, inputs=hashes, source_drift=drift, runs=runs,
    scope="Actual independent signed C host, actual installed Node/private sandbox helper, configured-store guest admission and actual absent helper. No SwiftUI/model/VM boot/guest service acceptance."), indent=2) + "\n")
