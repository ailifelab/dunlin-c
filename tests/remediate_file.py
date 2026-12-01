import io
import re
import runpy
import tempfile
from pathlib import Path

remediate = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/remediate-file.py'))['remediate']


class Review(io.StringIO):
    def __init__(self, approve, change=None):
        super().__init__()
        self.approve = approve
        self.change = change

    def readline(self):
        message = self.getvalue()
        assert "风险" in message and "SHA-256" in message and "sample" in message
        if self.change:
            self.change()
        return re.search(r"输入 ([0-9a-f]{8})", message)[1] if self.approve else "no"


with tempfile.TemporaryDirectory() as folder:
    target = Path(folder) / 'sample'
    source = Path(folder) / 'clean'
    target.write_bytes(b'fixture')
    source.write_bytes(b'clean')
    assert not remediate(target, source, Review(False))
    assert target.read_bytes() == b'fixture'
    try:
        remediate(target, source, Review(True, lambda: target.write_bytes(b'different')))
    except ValueError:
        pass
    else:
        raise AssertionError('stale authorization accepted')
    assert target.read_bytes() == b'different'
    assert remediate(target, source, Review(True))
    assert target.read_bytes() == b'clean'
    assert remediate(target, None, Review(True))
    assert not target.exists()
    assert sorted(p.read_bytes() for p in Path(folder).glob('.dunlin-quarantine-*/original')) == [b'clean', b'different']
print('PASS deny, changed identity, verified replacement, fresh quarantine approval and recovery copies')
