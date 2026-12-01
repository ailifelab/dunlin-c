"""A live directory lease follows object identity after rename and deletion."""
import contextlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

@contextlib.contextmanager
def open_workspace(path):
    with subprocess.Popen([sys.argv[1],path],stdin=subprocess.PIPE,stdout=subprocess.PIPE,universal_newlines=True) as p:
        try:
            assert p.stdout.readline().strip()=='ready'
            yield p
        finally:
            p.stdin.close()
            assert p.wait(timeout=10)==0

def run(process,cmd,allowed):
    process.stdin.write(cmd+'\n');process.stdin.flush()
    data=json.loads(process.stdout.readline())
    assert (data['status']==0)==allowed, data
    return data['output']

with tempfile.TemporaryDirectory() as tmp:
    parent=Path(tmp)
    child=parent/'child'
    child.mkdir()
    (parent/'out').mkdir()
    with open_workspace(parent) as outer,open_workspace(child) as inner:
        sentinel=child/'sentinel'
        sentinel.write_text('original')
        identity=sentinel.stat().st_ino
        moved=parent/'moved'
        child.rename(moved)
        child.mkdir()
        (child/'sentinel').write_text('replacement')
        run(outer,'echo 42 >out/result',True)
        run(outer,'echo changed >moved/sentinel',False)
        assert (moved/'sentinel').stat().st_ino==identity and (moved/'sentinel').read_text()=='original'
        assert (child/'sentinel').read_text()=='replacement'
        print('PASS live renamed root and untouched replacement; parent operations available')
        (moved/'sentinel').unlink();moved.rmdir()
        run(outer,'echo 43 >out/result',True)
        assert (parent/'out/result').read_text().strip()=='43'
        print('PASS unrelated work continues after deletion with original lease still live')
