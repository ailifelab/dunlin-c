"""只核验临时身份的原包偏好读取和已保存文件复核，不启动桌面或模型。"""
from pathlib import Path
import ctypes as C
import tempfile
import json
import os
import sys

lib = C.CDLL(sys.argv[1])
lib.dc_read_macos_preferences.argtypes = [C.c_char_p, C.c_int]
lib.dc_read_macos_preferences.restype = C.c_void_p
lib.dc_free.argtypes = [C.c_void_p]
lib.dc_free.restype = None
lib.dc_permissions_default.argtypes = [C.c_char_p]
lib.dc_permissions_default.restype = C.c_char_p

def read(flag):
    ptr = lib.dc_read_macos_preferences(os.fsencode(root), flag)
    if not ptr:
        return None
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)

def check(label, restore, saved, expected):
    original = path.read_bytes() if path.exists() else None
    first, second = read(0), read(1)
    actual = lib.dc_permissions_default(os.fsencode(root)).decode()
    print(label, 'restore', first is not None, 'saved', second is not None, 'default', actual)
    assert (first is not None, second is not None, actual) == (restore, saved, expected)
    if saved:
        assert first == second
    if first:
        assert first['theme']=='system' and first['showReasoning'] is False
        assert first.get('general',{}).get('defaultPermissionMode','request') == expected
    assert (path.read_bytes() if path.exists() else None) == original

with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    path = root/'settings.json'
    check('absent',True,False,'request')
    sample = b'{"general":{"defaultPermissionMode":"agent"}}'
    path.write_bytes(sample)
    for mode,restore,saved in [(0o600,True,True),(0o644,True,False),(0o640,True,False),(0o620,False,False)]:
        path.chmod(mode)
        check(oct(mode),restore,saved,'agent' if restore else 'request')
    path.chmod(0o600)
    other = root/'other'
    os.link(path,other)
    check('two-links',False,False,'request')
    path.unlink()
    path.symlink_to(other)
    check('symlink',False,False,'request')
    path.unlink()
    for label,body in [('empty',b''),('truncated',sample[:-1]),('wrong-type',b'{"theme":1,'+sample[1:]),
                       ('over-limit',sample.ljust(65537)),('limit',sample.ljust(65536))]:
        path.write_bytes(body)
        ok = label=='limit'
        check(label,ok,ok,'agent' if ok else 'request')
print('PASS file contract',Path(sys.argv[1]).name)
