"""只测本地设置，不请求模型、检索或系统钥匙串。"""
import sys,tempfile,os
from pathlib import Path
from run import repo,cli,sdk,out,sha
work=out/'.work'
fixture=work/'dunlin-search-fixture'
assert sys.platform=='darwin' and __debug__ and Path(os.environ['HOME'])==work/'home'
print('fixture',sha(fixture))
sys.path.insert(0,str(repo/'tests'))
sys.argv=[__file__,str(fixture),str(sdk),'fixture']
import cli_desktop_search as w
with tempfile.TemporaryDirectory(dir=work) as tmp:
    base=Path(tmp)
    root=base/'data'
    root.mkdir(mode=0o700)
    slots=base/'slots'
    slots.mkdir(mode=0o700)
    with w.opened(root,True),w.opened(root) as store:
        assert w.sdk.dc_bind_identity(store,b'local')
        saved=w.registry(store,True)
    def original(*args,code=0):
        w.cli=str(cli)
        try:return w.run(root,*args,code=code)
        finally:w.cli=str(fixture)
    def visible(rev,on,pending=False):
        w.public(original(w.show),rev,on,pending)
        if not on:w.public(original(w.check),rev,on,pending,"disabled")
        print('original CLI public state',rev,on,pending)
    helptext=original('--help')['help']
    for n in (w.show,w.check,w.enable,w.disable,w.rotate,w.clear):
        assert n in helptext
        original('--stdin',n,code=64)
        original(n,'SYNTHETIC-EXA-ARG',code=64)
    visible(0,False)
    w.cli=str(cli)
    w.terminal(root,0,w.enable,1,answer=b'no')
    w.cli=str(fixture)
    visible(0,False)
    print('PASS original CLI help, invalid syntax and cancellation')
    w.terminal(root,0,w.enable,1,fault="no-group")
    for bad in (b'',b'a b',b'bad\x00token',w.longest+b'X'):
        w.terminal(root,0,w.enable,1,key=bad)
    w.public(w.terminal(root,0,w.enable,0,key=w.one),1,True)
    events=(slots/'events').read_bytes()
    visible(1,True)
    assert (slots/'events').read_bytes()==events
    w.terminal(root,0,w.disable,69,answer=None)
    for fault in ('locked','invalid','no-group','missing'):
        w.run(root,w.check,code=1,fault=fault)
    for fault in ('save','mismatch','locked'):
        w.terminal(root,1,w.rotate,1,key=w.two,fault=fault)
        w.public(w.run(root,w.check),1,True,credential='available')
    w.sql(root,"CREATE TRIGGER fail_save BEFORE UPDATE ON web_search_settings BEGIN SELECT RAISE(ABORT,'PRIVATE_ERROR'); END")
    w.terminal(root,1,w.rotate,1,key=w.two)
    w.sql(root,"DROP TRIGGER fail_save")
    visible(1,True)
    print('PASS mock vault refusal, stale, 4097 bytes, failed rotation and SQL rollback')
    w.public(w.terminal(root,1,w.rotate,0,key=w.two),2,True)
    visible(2,True)
    w.public(w.terminal(root,2,w.rotate,0,key=w.longest,fault='remove'),3,True,True)
    visible(3,True,True)
    w.public(w.terminal(root,3,w.disable,0,fault='retained'),4,False,True)
    visible(4,False,True)
    w.public(w.terminal(root,4,w.clear,0),5,False)
    visible(5,False)
    assert not list(slots.glob('exa:*'))
    with w.opened(root) as store:
        assert w.settings(store)==(5,0,0) and w.registry(store)==saved
    for path in base.rglob('*'):
        if path.is_file() and not path.is_symlink():
            raw=path.read_bytes()
            assert b'SYNTHETIC-EXA-' not in raw and w.longest not in raw
    print('PASS rotation, 4096 bytes, pending cleanup, clear, registry unchanged, no credential content on disk')
