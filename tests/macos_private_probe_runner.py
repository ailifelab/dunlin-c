#!/usr/bin/env python3
"""Owned independent C host, unchanged SDK, actual sandbox helper; no model/UI."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess

p = argparse.ArgumentParser()
p.add_argument("stage", type=Path)
p.add_argument("report", type=Path)
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
stage, report = a.stage.resolve(), a.report.resolve()
assert stage.parent == root / "build/desktop" and (stage / "OWNER").is_file()
work = stage / "independent-host"
work.mkdir(mode=0o700)
report.mkdir(parents=True, exist_ok=True)
data, project = work / "data", work / "project"
for path in (data, project, project / "public"):
    path.mkdir(mode=0o700)
(project / "public/photo-viewer.js").write_text("// owned independent syntax input\nconst answer = 42;\n")
(project / "invalid.js").write_text("function (\n")
original = (project / "public/photo-viewer.js").read_bytes()
app = work / "Independent Probe.app"
macos = app / "Contents/MacOS"
macos.mkdir(parents=True)
executable = macos / "Probe"
(app / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
    CFBundleIdentifier="org.dunlin.desktop.acceptance", CFBundleExecutable="Probe",
    CFBundleName="Independent Probe", CFBundlePackageType="APPL", LSBackgroundOnly=True)))
from os import getuid
from pwd import getpwuid
normal = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app")
if os.environ.get("DUNLIN_TEST_XCODE_APP"):
    normal = Path(os.environ["DUNLIN_TEST_XCODE_APP"]).resolve(strict=True)
    assert normal.name == "Dunlin Copilot.app" and normal.parent.name == "Debug"
    subprocess.run(["codesign", "--verify", "--strict", "--deep", str(normal)], check=True)
helper = normal / "Contents/Helpers/Dunlin Project Command.app"
shutil.copytree(helper, app / "Contents/Helpers/Dunlin Project Command.app")
sdk = root / "build/desktop/xcode-Debug"
deps = root / "build/native-deps"
archives = [sdk / name for name in ("libdunlin-desktop.a", "libdunlin.a", "libdunlin-kernel.a")]
libraries = [deps / "macos26/lib/libjson-c.a", deps / "media-current/lib/libcurl.a",
             deps / "macos26/lib/libssl.a", deps / "macos26/lib/libcrypto.a",
             next(deps.glob("pcre2-*/lib/libpcre2-8.a"))]
sources = [root / "tests/macos_private_probe.c", Path(__file__),
           root / "dunlin-compact/platform/macos/workspace_local_execute.c",
           root / "dunlin-compact/platform/macos/workspace_local_execute.h",
           root / "dunlin-compact/platform/macos/workspace_local_command.c",
           root / "dunlin-compact/platform/macos/workspace_local_bundle.c",
           root / "dunlin-compact/platform/macos/workspace_runner_bundle.c"]
files = [*sources, *archives, *libraries, *[f for f in helper.rglob("*") if f.is_file()]]
digest = lambda f: hashlib.sha256(f.read_bytes()).hexdigest()
inputs = {str(f): digest(f) for f in files}
snapshots = work / "inputs"
for index, file in enumerate(files):
    snapshots.mkdir(exist_ok=True)
    shutil.copy2(file, snapshots / (str(index) + "-" + file.name))
command = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Iinclude",
           "-I" + str(deps / "macos26/include"), str(sources[0]),
           "-Wl,-force_load," + str(archives[0]), *map(str, archives[1:]), *map(str, libraries),
           *[value for name in ("Foundation", "LocalAuthentication", "Security", "CoreFoundation",
                               "SystemConfiguration", "CoreServices", "ImageIO", "CoreGraphics")
             for value in ("-framework", name)],
           "-lsqlite3", "-lxml2", "-liconv", "-lz", "-ledit", "-o", str(executable)]
env = dict(os.environ, HOME=str(stage / "home"), TMPDIR=str(stage / "tmp"))
runs = []

def run(label, command):
    log = report / (label + ".log")
    with log.open("x") as output:
        output.write(json.dumps(command) + "\n")
        output.flush()
        try:
            code = subprocess.run(command, cwd=root, env=env, stdout=output,
                                  stderr=subprocess.STDOUT, timeout=90).returncode
        except subprocess.TimeoutExpired:
            code = 124
    runs.append(dict(label=label, command=command, exit=code,
                     log=str(log.relative_to(root)), sha256=digest(log)))
    print(label, code, flush=True)
    return code

if run("build", command) == 0:
    if run("sign", ["codesign", "--force", "--sign", "-", "--options", "runtime", str(app)]) == 0:
        if run("signature", ["codesign", "--verify", "--strict", "--deep", str(app)]) == 0:
            node = shutil.which("node")
            assert node and Path(node).is_absolute()
            run("run", [str(executable), str(data), str(project), node])
drift = [name for name, sha in inputs.items() if digest(Path(name)) != sha]
assert (project / "public/photo-viewer.js").read_bytes() == original
ok = not drift and len(runs) == 4 and all(row["exit"] == 0 for row in runs)
(report / "results.json").write_text(json.dumps(dict(status="pass" if ok else "fail", inputs=inputs,
    source_drift=drift, runs=runs, executable_sha256=digest(executable) if executable.exists() else None,
    scope="Independent C SDK host and actual authenticated sandbox transport/installed Node. No Dunlin Swift app, credentials, model or UI. Native model acceptance remains separate."), indent=2) + "\n")
raise SystemExit(0 if ok else 1)
