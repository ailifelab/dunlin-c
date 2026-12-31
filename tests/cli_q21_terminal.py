"""非终端不得批准，且应在打开身份目录前说明需要终端。"""
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp) / 'uninitialized'
    for cmd in ('helper-run', 'helper-cancel'):
        for ident in ('a' * 32, 'bad'):
            p = subprocess.run([sys.argv[1], '--desktop-data', str(root), '--identity', 'local',
                                '--revision', '1', cmd, ident], input=b'yes\n',
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert p.returncode == 64 and not p.stdout and not root.exists(), (cmd, p)
            assert (b'interactive terminal' in p.stderr) == (len(ident) == 32), (cmd, p.stderr)
    print('PASS helper-run and helper-cancel require a terminal, reject malformed IDs and never open an identity')
