"""Exercise overlapping POSIX tool invocations through the real shell service."""
import pathlib
import subprocess
import sys
import tempfile
import time

probe = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    top = pathlib.Path(tmp)
    inner = top / 'child'
    inner.mkdir()
    for first, second in ((top, inner), (inner, top)):
        marker = first / 'ready'
        leader = subprocess.Popen([probe, 'echo ready >ready && sleep 1 && echo done >finished'], cwd=first)
        for _ in range(100):
            if marker.exists():
                break
            time.sleep(.02)
        assert marker.exists()
        follower = subprocess.Popen([probe, 'echo executed >observed'], cwd=second)
        time.sleep(.2)
        assert not (second / 'observed').exists() and follower.poll() is None
        assert leader.wait() == 0 and follower.wait() == 0
        assert (second / 'observed').read_text().strip() == 'executed'
        marker.unlink()
        (second / 'observed').unlink()
        print('PASS queued and resumed:', first.name, 'then', second.name)
