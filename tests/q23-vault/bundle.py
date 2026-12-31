"""原包 CLI、原始动态库、独立 Swift 宿主共用同一私有配置。"""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from verify_mac2 import cli, debug, sdk, verify, digest, work

P,S = C.c_void_p,C.c_char_p
secret = "ofm-"+"a"*32
private = (b"memory-",b"access_token",b"refresh_token",b"plan-kimi-",secret.encode(),b"credentialID")


def config(lib,directory):
    raw=lib.dc_read_view(os.fsencode(directory),b'{"op":"config.list"}')
    assert raw
    try:
        reply=json.loads(C.string_at(raw))
        assert reply["ok"]
        return reply["data"]
    finally:
        lib.dc_free(raw)


def ofm(lib,path):
    file=path/"test-settings.json"
    alias=path/"link"
    alias.symlink_to(file)
    data=dict(forwardKey=secret,enabled=True,standalonePort=39721)
    def read(code,address=None,source=file):
        endpoint,key=P(),P()
        rc=lib.dc_ofm_read_settings(os.fsencode(source),address,C.byref(endpoint),C.byref(key))
        assert rc==code,(rc,code)
        if rc:
            assert not endpoint and not key
            return
        try:
            assert C.string_at(key)==secret.encode()
            assert C.string_at(endpoint)==(address or b"http://127.0.0.1:39721/v1")
        finally:
            lib.dc_ofm_free_key(key)
            lib.dc_free(endpoint)
    file.write_text(json.dumps(data))
    file.chmod(0o644)
    read(1)
    file.chmod(0o600)
    read(1,source=alias)
    read(6,b"https://example.invalid/v1")
    read(0)
    file.write_text(json.dumps(dict(data,enabled=False)))
    read(4)
    print("PASS OFM settings, private regular file, symlink, permissions, remote override and disabled")


def run(lib,root,mode,revision,identity):
    path=root/"profiles"
    path.mkdir(mode=0o700)
    env=dict(os.environ,HOME=str(root),TMPDIR=str(root)+"/",CFFIXED_USER_HOME=str(root),
             XDG_CONFIG_HOME=str(root),XDG_CACHE_HOME=str(root),XDG_DATA_HOME=str(root))
    def call(*args,expected=0):
        result=subprocess.run([cli,"--desktop-data",path,"--json","--identity",identity,*args],
                              cwd=root,env=env,capture_output=True,input=b"",timeout=10)
        assert not result.stderr and result.returncode==expected,(args[0],expected,result.returncode)
        assert len(result.stdout.splitlines())==1 and all(word not in result.stdout for word in private)
        answer=json.loads(result.stdout)
        if expected:
            assert answer["status"]=="error" and answer["text"]
        return answer
    if mode=="terminal":
        assert call("identity-init")["identity"]==identity
        before=config(lib,path)
        ofm(lib,root)
        for cmd,args in [
            ("provider-connect",["new","Public","chat","http://127.0.0.1:39721/v1"]),
            ("provider-import-ofm",["new",str(root/"test-settings.json")]),
            *[(prefix+suffix,["fixture"]) for prefix in ("provider-key","model-key")
                                         for suffix in ("","-delete","-migrate")]]:
            for flags in [[],["--stdin"]]:
                call(*flags,"--revision","0",cmd,*args,expected=64)
            assert config(lib,path)==before
            print("PASS bundle rejects non-terminal and explicit stdin before credential I/O",cmd)
        for cmd in ("provider-check","provider-test","provider-usage"):
            call("--revision","0",cmd,"absent",expected=1)
            call("--revision","1",cmd,"absent",expected=69)
            assert config(lib,path)==before
            print("PASS bundle rejects missing and stale before contact",cmd)
        return
    exe=work/"bin"/target/"renew"
    result=subprocess.run([exe,mode],cwd=root,env=env,input=b"",capture_output=True,timeout=24)
    assert result.returncode==0 and b"FAIL" not in result.stdout and b"PASS" in result.stdout
    assert all(word not in result.stdout for word in private)
    print("SWIFT",mode,digest(exe),"exit",result.returncode)
    snapshot=config(lib,path)
    assert snapshot["revision"]==revision and not snapshot["models"] and not snapshot["connectionTests"]
    assert len(snapshot["providers"])==int(revision>0)
    if revision:
        p,=snapshot["providers"]
        assert p["credentialRevision"]==revision and p["authentication"]=="kimi-account"
    status=call("account-status","kimi")
    assert status==dict(identity=identity,account="kimi",providerID="kimi-account",revision=revision,
                        configured=bool(revision),conflict=False,linkedModels=0)
    assert config(lib,path)==snapshot
    for f in path.rglob("*"):
        if f.is_file():
            assert not any(s in f.read_bytes() for s in private[:3])
    print("PASS post-renewal CLI and dynamic config read agree",mode,status)


if __name__=="__main__":
    verify()
    target=sys.argv[1]
    path={"mac2":debug,"sdk3":sdk}[target]
    lib=C.CDLL(str(path))
    for name,types,ret in [("dc_read_view",[S,S],P),("dc_free",[P],None),
                            ("dc_ofm_read_settings",[S,S,C.POINTER(P),C.POINTER(P)],C.c_int),
                            ("dc_ofm_free_key",[P],None)]:
        fn=getattr(lib,name)
        fn.argtypes=types
        fn.restype=ret
    print("LOADED",digest(path),path)
    for name,rev in [("terminal",0),("unsaved",0),("rotated",1),("extra-register",1),
                     ("extra-rebind",2),("extra-revoke",1)]:
        with tempfile.TemporaryDirectory(prefix="dl-accounts-bundle-",dir=work/"tmp") as tmp:
            run(lib,Path(tmp),name,rev,"local")
