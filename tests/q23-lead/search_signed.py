"""macOS 包内命令的系统钥匙串往返。仅使用按全新目录派生的合成搜索槽，不发送搜索。"""
import hashlib
import os
from pathlib import Path
import sys
import tempfile
import uuid

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_search as search

assert __debug__ and sys.platform=="darwin" and search.mode=="offline"
assert "DerivedData" in Path(search.cli).parts and Path(search.cli).parent.name=="MacOS"
os.umask(0o077)
with tempfile.TemporaryDirectory(prefix="dl-search-",dir="/private/tmp") as temp:
    root=Path(temp)/"profiles"
    root.mkdir(mode=0o700)
    assert root.resolve()==root and not any(root.iterdir())
    assert search.run(root,"identity-init")["epoch"]==1
    first,second=(b"SYNTHETIC-EXA-"+uuid.uuid4().hex.encode() for _ in range(2))
    print("CLI",hashlib.sha256(Path(search.cli).read_bytes()).hexdigest())
    try:
        search.public(search.run(root,search.show),0,False)
        search.public(search.terminal(root,0,search.enable,0,key=first),1,True)
        search.public(search.run(root,search.check),1,True,credential="available")
        print("PASS private input, keychain readback and independent quiet lookup")
        search.public(search.terminal(root,1,search.rotate,0,key=second),2,True)
        search.public(search.run(root,search.check),2,True,credential="available")
        print("PASS rotation and retired key cleanup")
    finally:
        state=search.run(root,search.show)
        if state["enabled"] or state["pending_cleanup"]:
            rev=state["revision"]
            search.public(search.terminal(root,rev,search.clear,0),rev+1,False)
    search.public(search.run(root,search.check),3,False,credential="disabled")
    for p in root.rglob("*"):
        if p.is_file() and not p.is_symlink():
            raw=p.read_bytes()
            assert first not in raw and second not in raw
    print("PASS disabled, no pending cleanup, no cleartext inside desktop data. No network search.")
