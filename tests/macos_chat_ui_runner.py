#!/usr/bin/env python3
"""Headless production AppKit/layout regressions, with caller-owned outputs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

p = argparse.ArgumentParser()
p.add_argument("stage", type=Path)
p.add_argument("report", type=Path)
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
stage, report = a.stage.resolve(), a.report.resolve()
assert stage.is_relative_to(root / "build/desktop")
stage.mkdir(parents=True, exist_ok=False)
report.mkdir(parents=True, exist_ok=True)
for name in ("home", "tmp", "modules"):
    (stage / name).mkdir()
env = dict(os.environ, HOME=str(stage / "home"), TMPDIR=str(stage / "tmp"))
ui = root / "dunlin-copilot/macos/Sources/DunlinApp"
workspace = ui / "Workspace/WorkspaceView.swift"
text = workspace.read_text()
layout = text[text.index("private struct ComposerControlsLayout: Layout"):text.index("struct NavigationSymbol: View")]
# Keep the private production layout and checks in one file, preserving Swift's
# file-private visibility without changing production access or the algorithm.
combined = stage / "layout.swift"
combined.write_text("import SwiftUI\n" + layout + (root / "tests/macos_chat_ui_layout.swift").read_text())
sources = [workspace, ui / "Agent/ToolApprovalPanel.swift", ui / "Agent/ApprovalArgumentsView.swift",
           ui / "Settings/GeneralPreferences.swift", root / "tests/macos_chat_ui_layout.swift",
           root / "tests/macos_approval_arguments.swift", Path(__file__)]
digest = lambda f: hashlib.sha256(f.read_bytes()).hexdigest()
inputs = {str(f.relative_to(root)): digest(f) for f in sources}
runs = []

def run(label, command):
    log = report / (label + ".log")
    with log.open("x") as out:
        out.write(json.dumps(command) + "\n")
        out.flush()
        try:
            code = subprocess.run(command, cwd=root, env=env, stdout=out,
                                  stderr=subprocess.STDOUT, timeout=180).returncode
        except subprocess.TimeoutExpired:
            code = 124
    runs.append(dict(label=label, command=command, exit=code,
                     log=str(log.relative_to(root)), sha256=digest(log)))
    print(label, code, flush=True)
    return code

base = ["swiftc", "-swift-version", "5", "-parse-as-library", "-module-cache-path", str(stage / "modules"), "-framework", "AppKit"]
if run("layout-fixed-build", base + ["-framework", "SwiftUI", str(sources[1]), str(sources[2]), str(sources[3]), str(combined), "-o", str(stage / "layout")]) == 0:
    run("layout-fixed-run", [str(stage / "layout")])
if run("arguments-build", base + [str(sources[2]), str(sources[5]), "-o", str(stage / "arguments")]) == 0:
    for case in ("patch", "edit-alias", "write", "exec", "shell", "generic", "secrets", "malformed", "headers", "key-collision", "layout"):
        run("arguments-" + case, [str(stage / "arguments"), case])
drift = [name for name, value in inputs.items() if digest(root / name) != value]
ok = not drift and len(runs) == 14 and all(r["exit"] == 0 for r in runs)
(report / "ui-tests.json").write_text(json.dumps(dict(status="pass" if ok else "fail", inputs=inputs, source_drift=drift, runs=runs,
    scope="Headless production AppKit, exact composer layout and approval rendering; native real-model acceptance separate"), indent=2) + "\n")
raise SystemExit(0 if ok else 1)
