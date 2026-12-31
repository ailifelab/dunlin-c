import sys,os,subprocess,tempfile,time,json,pty,select
from pathlib import Path
from contextlib import closing
sys.path.insert(0,'tests')
import cli_desktop_grants as g

def wait(name):
    for _ in range(500):
        if (base/name).exists():return
        if child.poll()!=None:raise RuntimeError((child.returncode,name))
        time.sleep(.04)
    raise TimeoutError(name)

def show(chat,count,revoked,closed=False):
    reply=f.call("permission-paths",chat)
    print("permission-paths",reply)
    assert reply==dict(identity='local',chat=chat,grants=count,runs=0 if closed else 2 if chat=='alpha' else 1,revokedRuns=revoked,revoked=False)

def save(answer,code):
    master,slave=pty.openpty()
    try:
        with subprocess.Popen(f.command(['permissions','alpha','request'],'local'),env=f.env,cwd=base,stdin=slave,stderr=slave,stdout=subprocess.PIPE) as p:
            text=b''
            while b'[y/N]' not in text:
                assert select.select([master],[],[],5)[0]
                text+=os.read(master,2048)
            assert b'from agent to request' in text,text
            os.write(master,answer+b'\n')
            out=p.communicate(timeout=8)[0]
            print('saved permissions',answer,p.returncode,out)
            assert p.returncode==code
    finally:
        os.close(master)
        os.close(slave)

with tempfile.TemporaryDirectory() as folder,closing(g.Fixture(Path(folder))) as f:
    base=Path(folder)
    files=base/'owned'
    files.mkdir()
    for i in range(3):(files/f'file{i}').write_text('q23-private')
    (f.root/'settings.json').write_bytes(g.encode(dict(profileID="",theme="system",showReasoning=False,general=dict(defaultPermissionMode="agent"))))
    with f.writer() as (_,owner):
        for chat in (b'alpha',b'beta'):
            assert g.sdk.dc_add_chat(owner,chat,chat,b'')
        with f.sql() as db:
            g.tool(db,22,'alpha','temporary_path_access','denied',json.dumps(dict(path='/PRIVATE',scope='file',access='read')))
    audit=f.call("permission-path-audit","alpha")
    print("permission-path-audit",audit)
    row,=audit['grants']
    assert row['scope']=='file' and row['access']=='read' and row['status']=='denied'
    assert f.call('permissions','alpha')['mode']=='agent'
    f.call("permissions","alpha","request",code=64,body=b'y\n')
    save(b'n',1)
    assert f.call('permissions','alpha')['mode']=='agent'
    save(b'y',0)
    assert f.call('permissions','alpha')['mode']=='request'
    assert f.call('permissions','beta')['mode']=='agent'
    child=subprocess.Popen([sys.argv[3],str(base),'--data-dir',str(f.root)],cwd=base,env=f.env)
    try:
        wait('seeded')
        wait("d/command-server.json")
        time.sleep(.65)
        show('alpha',2,0)
        show('beta',1,0)
        f.call("permission-revoke-paths","alpha",code=64,body=b'revoke\n')
        f.review('permission-revoke-paths','alpha',word='no',code=1)
        show('alpha',2,0)
        result=f.review("permission-revoke-paths","alpha",word="revoke")
        print("permission-revoke-paths",result)
        assert result['revoked'] and result['grants']==0 and result['revokedRuns']==2
        show('alpha',0,2)
        show('beta',1,0)
        (base/'cli').touch()
        wait('gui')
        show('beta',0,1)
        show('alpha',0,2)
        (base/'inspect').touch()
        wait('closed')
        show('beta',0,0,True)
        show('alpha',0,0,True)
        (base/'done').touch()
        assert child.wait(timeout=15)==0
        f.call('permission-paths','alpha',code=69)
        assert f.call('permissions','alpha')['mode']=='request'
        assert f.call('permissions','beta')['mode']=='agent'
        print("PASS both revoke directions, decline, isolated sibling, durable settings")
    finally:
        (base/'done').touch()
        if child.poll()==None:child.wait(timeout=40)
