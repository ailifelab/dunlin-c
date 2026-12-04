#!/usr/bin/env python3
"""Run the unchanged production coordinator with controlled host deliveries + real C cancellation.

This verifies orchestration, not real-model/native UI or external revocation.
The caller owns the output directory; no credentials or application data used.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

p = argparse.ArgumentParser()
p.add_argument('output', type=Path)
args = p.parse_args()
root = Path(__file__).resolve().parents[1]
out = args.output.resolve()
assert root / 'build' in out.parents
out.mkdir(parents=True, exist_ok=True)
(out / 'OWNER').write_text('Application grant batch isolated production-coordinator probe; parent archives/removes.\n')
agent = root / 'dunlin-copilot/macos/Sources/DunlinApp/Agent'
models = root / 'dunlin-copilot/macos/Sources/DunlinApp/Providers/Models.swift'
grant_store = agent / 'GrantStore.swift'
text = models.read_text()
store = grant_store.read_text()
extracted = ('import Foundation\n' + text[text.index('struct GrantRecord:'):text.index('struct SkillResource:')]
             + store[store.index('struct PlatformGrant:'):store.index('private struct RevocationAttempt:')])
(out / 'GrantModels.swift').write_text(extracted)
inputs = [models, grant_store, agent / 'ApplicationGrantBatch.swift', agent / 'GrantCancellation.swift',
          root / 'modules/grants/cancellation.c', root / 'include/dunlin/grant_cancellation.h',
          root / 'tests/application_grant_batch.swift', Path(__file__).resolve()]
(out / 'inputs.json').write_text(json.dumps([{ 'path':str(path.relative_to(root)),
  'sha256':hashlib.sha256(path.read_bytes()).hexdigest()} for path in inputs], indent=2))
commands = [
 ['xcrun','clang','-std=c11','-Wall','-Wextra','-Werror','-I',str(root/'include'),'-c',str(root/'modules/grants/cancellation.c'),'-o',str(out/'cancellation.o')],
 ['xcrun','swiftc','-swift-version','5','-warnings-as-errors','-I',str(root/'dunlin-copilot/macos/Sources/CDesktop'),'-Xcc','-I'+str(root/'include'),str(out/'GrantModels.swift'),str(agent/'ApplicationGrantBatch.swift'),str(agent/'GrantCancellation.swift'),str(root/'tests/application_grant_batch.swift'),str(out/'cancellation.o'),'-o',str(out/'probe')],
 [str(out/'probe')],
]
records=[]
for command in commands:
 result=subprocess.run(command,capture_output=True,text=True)
 records.append({'command':command,'exit_code':result.returncode,'stdout':result.stdout,'stderr':result.stderr})
 (out/'commands.json').write_text(json.dumps(records,indent=2))
 print(result.stdout,end='');print(result.stderr,end='')
 if result.returncode: raise SystemExit(result.returncode)
