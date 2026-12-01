"""Exercise two simultaneous real tool services. Paths and contents are checked independently."""
import contextlib
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

@contextlib.contextmanager
def session(root):
    with subprocess.Popen([sys.argv[1], str(root)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        try:
            assert proc.stdout.readline().strip() == 'ready'
            yield proc
        finally:
            proc.stdin.close()
            assert proc.wait(timeout=8) == 0

def send(proc, cmd):
    proc.stdin.write(cmd + '\n')
    proc.stdin.flush()

def result(proc, success):
    reply = json.loads(proc.stdout.readline())
    assert (reply['status'] == 0) == success, reply
    return reply['output']

def check(sentinel):
    return str(sentinel.resolve(strict=True)), sentinel.stat().st_ino, hashlib.sha256(sentinel.read_bytes()).hexdigest()

with tempfile.TemporaryDirectory() as tmp:
    parent = Path(tmp).resolve()
    child = parent / 'nested' / 'child'
    child.mkdir(parents=True)
    for w in (parent, child):
        (w / 'out').mkdir()
        (w / 'sentinel').write_text('original')
        (w / 'main.c').write_text('#include <stdio.h>\nint main(void){puts("42");}')
    with session(parent) as outer, session(child) as inner:
        for a, b, first, second in ((outer, inner, parent, child), (inner, outer, child, parent)):
            send(a, 'echo ready > out/ready && sleep 1 && echo done >out/done')
            marker = first / 'out/ready'
            for _ in range(100):
                if marker.exists():
                    break
                time.sleep(.02)
            assert marker.exists()
            send(b, 'echo waited > out/waited')
            time.sleep(.2)
            assert not (second / 'out/waited').exists()
            result(a, True)
            result(b, True)
            print('PASS waited and resumed',first,'then',second,flush=True)
            for cmd in ('sh -c \'printf changed > "$1"\' sh', "python3 -c 'import os,sys;os.rename(sys.argv[1],\"out/moved\")'", 'rm -f'):
                sentinel = first / 'sentinel'
                before = check(sentinel)
                send(b, cmd + ' "' + str(sentinel) + '"')
                result(b, False)
                assert check(sentinel) == before and not (second / 'out/moved').exists()
                print('PASS refused',cmd,'path/inode/SHA256',before,flush=True)
            send(b,'echo new > "'+str(first/'blocked-new')+'"')
            result(b,False)
            assert not (first/'blocked-new').exists()
            root_output = len(sys.argv)>2 and sys.argv[2]=='root-output'
            send(b, 'cc main.c -o program && ./program' if root_output else 'cd out && cc ../main.c -o program && ./program')
            output=result(b,True)
            assert output=='exit_code=0\n42\n' and (second/('program' if root_output else 'out/program')).is_file()
            print('PASS compile and run',second,'42',flush=True)
            marker.unlink()
            (second/'out/waited').unlink()
