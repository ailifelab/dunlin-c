"""Synthetic pre-operation events on macOS. No Endpoint Security subscription."""
import os
from pathlib import Path
import tempfile

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    for op in ('held-write', 'rename-over', 'atomic-replace', 'delete'):
        path, incoming = root / 'marked', root / 'incoming'
        path.write_bytes(b'original')
        incoming.write_bytes(b'replacement')
        with path.open('r+b', buffering=0) as held:
            mark = path.stat()
            for decision in (False, False, True):
                before = {p: (p.stat().st_ino, p.read_bytes()) for p in (path, incoming)}
                assert (mark.st_dev, mark.st_ino) == (path.stat().st_dev, path.stat().st_ino)
                print(f'SIM {op} path={path} risk=original path or content may be lost allow={decision}')
                if decision:
                    if op == 'held-write':
                        held.write(b'changed!')
                    elif op == 'delete':
                        path.unlink()
                    else:
                        os.replace(incoming, path)
                else:
                    assert before == {p: (p.stat().st_ino, p.read_bytes()) for p in before}
            if op == 'delete':
                assert not path.exists()
            elif op == 'held-write':
                assert path.read_bytes() == b'changed!'
            else:
                assert not incoming.exists() and path.read_bytes() == b'replacement'
