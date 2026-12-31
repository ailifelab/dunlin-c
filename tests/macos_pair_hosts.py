"""独立终端仅拒绝固定夹具，不执行任何工具。"""
import os
import pty
import select
import subprocess
import tempfile
from pathlib import Path

base = Path(os.environ.get('DUNLIN_PAIR_HOSTS', 'build/tool2')).resolve()
assert Path('build').resolve() in base.parents
with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as root:
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([base/'cli', root], stdin=slave, stdout=slave, stderr=slave) as proc:
            try:
                data = b''
                while b'[deny] ' not in data:
                    assert select.select([master], [], [], 4)[0], data
                    data += os.read(master, 4096)
                os.write(master, b'deny\n')
                assert proc.wait(timeout=4) == 0
                while select.select([master], [], [], 0)[0]:
                    data += os.read(master, 4096)
                print(data.decode())
                assert data.count(b'Type allow') == 1 and b'PRIVATE' not in data
                assert b'Job childA, generation 3, chat chatA, tool' in data
                assert b'#1=running #2=succeeded' in data and b'#1=failed #2=succeeded' in data
                assert data.count(b'Subagents') == 7 and b'#8=unknown' in data
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)
