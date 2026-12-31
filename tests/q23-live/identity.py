import sys,os,subprocess,tempfile,time,json
from pathlib import Path
sys.path.insert(0,'tests')
import cli_desktop_grants as g
from contextlib import closing

with tempfile.TemporaryDirectory() as folder,closing(g.Fixture(Path(folder))) as f:
    root=Path(folder)
    cat=g.sdk.dc_identity_open(os.fsencode(f.root))
    assert cat
    for name in ['other','broken']:
        rows=g.data(g.sdk.dc_identity_request(cat,g.encode(dict(op='create',id=name,name=name,kind='person',members=[]))))
    g.sdk.dc_identity_close(cat)
    dirs={row['id']:Path(row['directory']) for row in rows if row['id'] in ['local','other','broken']}
    assert len(dirs)==3
    damaged=b'{"general":{"defaultPermissionMode":"agent"}'
    for name,path in dirs.items():
        assert path.is_relative_to(f.root)
        owner=g.sdk.dc_open(os.fsencode(path))
        assert owner and g.sdk.dc_bind_identity(owner,name.encode())
        try:
            for chat in [b'owned',b'fixed']:
                assert g.sdk.dc_add_chat(owner,chat,b'offline',b'')
            g.data(g.sdk.dc_workspace_request(owner,g.encode(dict(op='permissions.set',chat='fixed',mode='request'))))
        finally:
            g.sdk.dc_close(owner)
        mode='agent' if name=='other' else 'request'
        (path/'settings.json').write_bytes(damaged if name=='broken' else g.encode(dict(general=dict(defaultPermissionMode=mode))))
    with subprocess.Popen([sys.argv[3],str(root),'--data-dir',str(f.root)],env=f.env,cwd=root) as proc:
        for index,name in enumerate(['local','other','local','broken','other','local']):
            marker=root/f'seen-{index}'
            for _ in range(650):
                if marker.exists():break
                assert proc.poll() is None,proc.returncode
                time.sleep(.04)
            assert marker.read_text()==name
            expected='agent' if name=='other' else 'request'
            for chat,mode in [('owned',expected),('fixed','request')]:
                # 原授权夹具只接受 local，切换用例必须核对各自的真实身份。
                command=f.command(['permissions',chat],name)
                reply=subprocess.run(command,cwd=root,env=f.env,input=b'',capture_output=True,timeout=10)
                g.redacted(reply.stdout+reply.stderr)
                assert reply.returncode==0 and len(reply.stdout.splitlines())==1,reply
                seen=json.loads(reply.stdout)
                print('CLI',index,seen)
                assert seen==dict(identity=name,chat=chat,mode=mode)
            f.call('permissions','owned',identity='other' if name=='local' else 'local',code=69)
            Path(str(marker)+'.ok').touch()
        assert proc.wait(timeout=10)==0
    for name,path in dirs.items():
        content=(path/'settings.json').read_bytes()
        if name=='broken':assert content==damaged
        else:assert json.loads(content)['general']['defaultPermissionMode']==('agent' if name=='other' else 'request')
    print('PASS per-identity legacy defaults, explicit override, wrong identity, malformed data and cold persistence')
