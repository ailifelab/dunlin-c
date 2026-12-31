"""Offline source selection must never silently fetch or accept a corrupt pin."""
import hashlib
import runpy
import tempfile
from pathlib import Path
from unittest.mock import patch

fetch = runpy.run_path(str(Path(__file__).resolve().parents[1] /
                          'scripts/build-macos-pcre2.py'))['fetch']
with tempfile.TemporaryDirectory() as tmp, patch('urllib.request.urlopen',
        side_effect=AssertionError('unexpected download')):
    root = Path(tmp)
    fetch.__globals__['ROOT'] = root
    cache = root / 'build/native-deps/downloads/source.tar.gz'
    cache.parent.mkdir(parents=True)
    cache.write_bytes(b'locked')
    pin = dict(url='https://example.invalid/source.tar.gz',
               sha256=hashlib.sha256(b'locked').hexdigest())
    fetch(pin, root / 'good')
    assert (root / 'good').read_bytes() == b'locked'
    cache.write_bytes(b'corrupt')
    try:
        fetch(pin, root / 'bad')
    except RuntimeError as error:
        assert 'hash mismatch' in str(error)
    else:
        raise AssertionError('accepted corrupt source')
    assert cache.read_bytes() == b'corrupt'
print('PASS offline PCRE2 source and checksum rejection')
