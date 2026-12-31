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
ownership = patch['root_ownership']
if ownership['original_sha256'] != patch['patched_sha256']:
    raise SystemExit('json-c patch chain does not match')
if hashlib.sha256(data).hexdigest() == ownership['patched_sha256']:
    sys.exit(0)
# 已按旧构建完成第一步的目录可继续升级。两次替换全部核验后才写入。
for step in (patch, ownership):
    digest = hashlib.sha256(data).hexdigest()
    if digest == step['patched_sha256']:
        continue
    old = step['old'].encode()
    if digest != step['original_sha256'] or not old or data.count(old) != 1:
        raise SystemExit('json-c patch input does not match pinned source')
    data = data.replace(old, step['new'].encode())
    if hashlib.sha256(data).hexdigest() != step['patched_sha256']:
        raise SystemExit('json-c patch output does not match pinned digest')
target.write_bytes(data)
