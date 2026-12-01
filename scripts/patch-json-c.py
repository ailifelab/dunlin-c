#!/usr/bin/env python3
"""Apply the hash-checked Release container-free fix to pinned json-c 0.19."""
import hashlib
import json
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
patch = json.loads((root / 'vendor/native-macos/json-c-release-free.json').read_text())
target = Path(sys.argv[1]) / 'json_object.c'
data = target.read_bytes()
digest = hashlib.sha256(data).hexdigest()
if digest == patch['patched_sha256']:
    sys.exit(0)
if digest != patch['original_sha256'] or data.count(patch['old'].encode()) != 1:
    raise SystemExit('json-c patch input does not match pinned source')
data = data.replace(patch['old'].encode(), patch['new'].encode())
assert hashlib.sha256(data).hexdigest() == patch['patched_sha256']
target.write_bytes(data)
