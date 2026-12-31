"""真实目录双向轮换，比较生产 Swift 恢复、落盘、原包 CLI 与 C 默认权限。"""
import sys, os, json, subprocess, tempfile
from pathlib import Path
from run import cli,sdk as lib,sha,out,repo
host=out/'.work/Host'
assert sys.platform=='darwin' and __debug__
os.umask(0o077)
for p in [Path(__file__),host,lib,cli]:
    print(sha(p),p)
sys.argv=[__file__,str(cli),str(lib)]
sys.path.insert(0,str(repo/'tests'))
from cli_desktop_prefs import seed,writer,read,show,write,call,sdk
from cli_desktop_remote_settings import catalog_request,switch

with tempfile.TemporaryDirectory(dir=out/'.work') as base:
    for name in ('HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','TMPDIR','XDG_CACHE_HOME'):
        os.environ[name]=base
    base=Path(base)
    root=seed(base)
    file=root/'settings.json'
    def swift(*args):
        subprocess.run([str(host),str(root),*args],check=True,cwd=base,timeout=20)
    with writer(root) as (cat,_):
        ids=catalog_request(cat,'create',id='other',name='合成身份',kind='person',members=[])
        other=Path(next(x['directory'] for x in ids if x['id']=='other'))
        assert other.is_relative_to(base)
    alt=other/'settings.json'
    def minimal(mode):
        return json.dumps(dict(general=dict(defaultPermissionMode=mode)),separators=(',',':')).encode()
    for a,b in [('agent','full-access'),('full-access','request'),('request','agent')]:
        file.write_bytes(minimal(a))
        alt.write_bytes(minimal(b))
        before=show(root)
        assert before['settings']['default-permission']==a and before['settings']['theme']=='system'
        assert file.read_bytes()==minimal(a)
        swift('legacy-switch',a,b)
        state=show(root)
        assert state['settings']['default-permission']==a and state['settings']['theme']=='dark'
        assert read(root,'permissions.get',chat='second')['mode']==a
        assert read(root,'permissions.get',chat='first')['mode']=='agent'
        assert json.loads(alt.read_bytes())['general']['defaultPermissionMode']==b
        assert all((p.stat().st_mode&0o777)==0o600 for p in (file,alt))
        switch(root,'other')
        from cli_desktop_controls import invoke
        reply=invoke(root,'--identity','other','--json','settings-show')
        assert reply['identity']=='other' and type(reply['revision']) is int
        assert len(reply['etag'])==64 and 'defaultPermissionMode' not in json.dumps(reply)
        right=reply['settings']
        assert right['default-permission']==b and right['theme']=='light' and right['text-size']=='large'
        switch(root,'local')
        write(root,show(root),'theme','light')
        swift('legacy-reopen',a)
        assert read(root,'permissions.get',chat='second')['mode']==a
        print('PASS legacy',a,b,'显式单聊 agent 不变，继承聊天',a,'文件 0600，双向切换后 CLI 与 Swift 重开一致')
    file.write_bytes(minimal('full-access'))
    alt.write_bytes(b'{}')
    swift('legacy-invalid-target','full-access')
    assert alt.read_bytes()==b'{}' and show(root)['settings']['default-permission']=='full-access'
    file.write_bytes(minimal('agent'))
    swift('legacy-limit','agent')
    for raw in [b'{}',b'{',b'{"general":{"defaultPermissionMode":"other"}}',
                b'{"general":{"defaultPermissionMode":"agent","defaultPermissionMode":"request"}}',
                b'{"profileID":null,"general":{"defaultPermissionMode":"full-access"}}',
                minimal('agent')+b' '*65536]:
        file.write_bytes(raw)
        swift('legacy-reject')
        call(root,'settings-show',code=1)
        assert read(root,'permissions.get',chat='second')['mode']=='request' and file.read_bytes()==raw
    file.write_bytes(minimal('full-access'))
    link=base/'link'
    os.link(file,link)
    swift('legacy-reject')
    file.unlink()
    file.symlink_to(link)
    swift('legacy-reject')
    assert file.is_symlink() and link.read_bytes()==minimal('full-access')
    print('PASS 损坏目标不沿用高权限，回切不覆盖，错误格式、双键、超限、硬链接和符号链接拒绝')
