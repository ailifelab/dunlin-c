"""使用临时目录核对包外摘要和消费方必需功能。"""
from pathlib import Path
import hashlib
import json
import subprocess
import sys
import tempfile


def check(path, pin, error=None):
    run = subprocess.run([sys.executable, '-BS', verifier, str(path), pin],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if error:
        if run.returncode == 0 or run.stdout or error.encode() not in run.stderr:
            raise RuntimeError((error, run.returncode, run.stderr))
    elif run.returncode or run.stdout.decode().strip() != doc['manifest_sha256']:
        raise RuntimeError(run.stderr)


verifier, index, trusted = sys.argv[1:]
index = Path(index)
doc = json.loads(index.read_bytes())
check(index, trusted)
check(index, '0' * 64, 'index digest')
with tempfile.TemporaryDirectory() as tmp:
    trial = Path(tmp) / 'index.json'

    def reject(key, value, error):
        candidate = json.loads(index.read_bytes())
        node = candidate['sdk']
        for part in key[:-1]:
            node = node[part]
        if value is None:
            del node[key[-1]]
        else:
            node[key[-1]] = value
        data = json.dumps(candidate).encode()
        trial.write_bytes(data)
        # 为负例生成匹配摘要，确保拒绝来自能力核对，而非外层哈希。
        check(trial, hashlib.sha256(data).hexdigest(), error)

    for key in ('sdk', 'kernel', 'agent', 'struct_size'):
        reject(['abi', key], 0, 'incompatible ABI')
    for name in doc['sdk']['features']:
        reject(['features', name], None, 'required feature')
    reject(['required_mask'], 0, 'required feature')
    reject(['external_runtime_bundled'], True, 'SDK scope')
    reject(['target'], 'x86_64-linux-gnu', 'target')
print('PASS trusted index, wrong digest, ABI/size, individual features, mask, scope and target')
