"""在指定临时目录区分缺省读取与已保存私有文件读取。"""
import ctypes as C
import json, os, sys
from pathlib import Path

base=Path(sys.argv[2])
assert base/"home"==Path.home() and sys.platform=="darwin"
root=base/"reader"
root.mkdir(mode=0o700)
file=root/"settings.json"
lib=C.CDLL(sys.argv[1])
read=lib.dc_read_macos_preferences
read.argtypes,read.restype=[C.c_char_p,C.c_int],C.c_void_p
lib.dc_free.argtypes,lib.dc_free.restype=[C.c_void_p],None

def inspect(flag):
    ptr=read(os.fsencode(root),flag)
    if not ptr:
        return None
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)

def snapshot():
    return [(p.name,p.lstat().st_mode,p.lstat().st_ino,p.lstat().st_mtime_ns,p.read_bytes()) for p in sorted(root.iterdir())]

def check(label,normal,private):
    before=snapshot()
    actual=[inspect(0),inspect(1)]
    assert actual==[normal,private] and snapshot()==before,(label,actual)
    print("PASS",label,actual)

default=dict(profileID="",theme="system",showReasoning=False)
check("缺文件",default,None)
for mode in ("request","agent","full-access"):
    legacy=dict(general=dict(defaultPermissionMode=mode))
    raw=json.dumps(legacy).encode()
    full={**default,**legacy}
    file.write_bytes(raw)
    for bits,a,b in [(0o600,full,full),(0o644,full,None),(0o620,None,None)]:
        file.chmod(bits)
        check((mode,oct(bits)),a,b)
file.chmod(0o600)
for value in (b"",b"{}",b"{",b'{"general":{"defaultPermissionMode":"invalid"}}',raw.ljust(65537)):
    file.write_bytes(value)
    check(("损坏或超限",len(value)),None,None)
file.write_bytes(raw.ljust(65536))
check("65536 字节",full,full)
peer=root/"peer"
os.link(file,peer)
check("硬链接",None,None)
file.unlink()
file.symlink_to(peer)
check("符号链接",None,None)
