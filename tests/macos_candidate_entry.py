#!/usr/bin/env python3
"""Validate the standalone SwiftPM candidate's actual launch/signing entry.

This check deliberately does not apply to Xcode Debug stub/dylib layouts.
"""
import argparse
import hashlib
import json
import pathlib
import plistlib
import subprocess

p=argparse.ArgumentParser()
p.add_argument('app',type=pathlib.Path)
p.add_argument('report',type=pathlib.Path)
a=p.parse_args()
assert not a.report.exists(), 'Preserve earlier entry evidence'
app=a.app.resolve()
info=plistlib.loads((app/'Contents/Info.plist').read_bytes())
entries=sorted(f.name for f in (app/'Contents/MacOS').iterdir())
actual=app/'Contents/MacOS'/info['CFBundleExecutable']
run=subprocess.run(['codesign','-d','-r-','--verbose=2',str(actual)],capture_output=True,text=True)
checks=dict(entry=info['CFBundleExecutable']=='DunlinApp',
            single_standalone_entry=entries==['DunlinApp'],
            identifier=info['CFBundleIdentifier']=='org.dunlin.desktop',
            developer_id=run.returncode==0 and 'Authority=Developer ID Application:' in run.stderr
              and 'TeamIdentifier=not set' not in run.stderr)
result=dict(status='pass' if all(checks.values()) else 'fail',checks=checks,
            version=info['CFBundleVersion'],entry=info['CFBundleExecutable'],entries=entries,
            executable_sha256=hashlib.sha256(actual.read_bytes()).hexdigest(),signature=run.stderr,
            limits='Standalone entry identity/signature only; no launch or credential access')
a.report.write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(checks))
raise SystemExit(0 if all(checks.values()) else 1)
