"""沿用原 11 字段与冷热读回断言。只将保存偏好交给能核验助手的签名命令。"""
import hashlib,json,os,pty,select,subprocess,sys
from contextlib import contextmanager
from pathlib import Path
original=Path("tests/cli_q21_gap.py").resolve()

def enable(cli,seed):
    cmd=[cli,"--desktop-data",seed.root,"--json","--identity","local"]
    def state():
        val=json.loads(subprocess.check_output(cmd+["shell-status","shell"],timeout=20))
        print("signed shell-status",val)
        return val
    assert state()["supported"] and not state()["enabled"]
    a,b=pty.openpty()
    try:
        with subprocess.Popen(cmd+["shell-set","shell","on"],stdin=b,stderr=b,stdout=subprocess.PIPE) as proc:
            prompt=b""
            while b"to confirm [cancel]" not in prompt:
                assert a in select.select([a,proc.stdout],[],[],20)[0],prompt
                prompt+=os.read(a,4096)
            print("signed preference only",prompt)
            assert b"Identity local, chat shell" in prompt and b"Enable persistent Bash" in prompt and b"Commands still need approval" in prompt
            os.write(a,b"enable\n")
            out=proc.communicate(timeout=20)[0]
            assert proc.returncode==0,out
            assert json.loads(out)==state()
            return json.loads(out)
    finally:
        os.close(a);os.close(b)

@contextmanager
def reopen(seed):
    lib=seed.lib
    catalog=lib.dc_identity_open(bytes(seed.root))
    assert catalog
    try:
        seed.db=lib.dc_open(bytes(seed.root))
        assert seed.db
        try:
            assert lib.dc_bind_identity(seed.db,b"local")
            yield
        finally:
            lib.dc_close(seed.db)
            seed.db=None
    finally:
        lib.dc_identity_close(catalog)

src=original.read_text()
old='        enabled = seed.call("permissions.shell.set", chat="shell", enabled=True)'
assert src.count(old)==1
src=src.replace(old,'    enabled = enable(cli,seed)\n    with reopen(seed):')
print("预算入口",hashlib.sha256(src.encode()).hexdigest())
exec(compile(src,str(original),"exec"),dict(__name__="__main__",__file__=str(original),enable=enable,reopen=reopen))
