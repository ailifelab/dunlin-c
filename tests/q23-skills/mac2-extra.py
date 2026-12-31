"""沿用原用例，额外在导入前验证文件边界并检查另一台服务器。"""
from pathlib import Path
source=Path(__file__).with_name('cross.py').read_text()
anchor="    swift(other,'recipient',bad,exported['digest'])"
assert source.count(anchor)==1
source=source.replace(anchor,"""    exact=t.encode(exported).ljust(65536,b' ')
    shared=recipient/'shared.json'
    shared.write_bytes(exact)
    (recipient/'link').symlink_to(shared)
    (recipient/'over').write_bytes(exact+b' ')
    os.mkfifo(recipient/'pipe')
    swift(other,'fileEdges',exported['digest'])
    assert not cmd(other,'skill-list')['skills']
    print('PASS H12 preview has no install side effects',len(exact),t.digest(exact))
"""+anchor)
anchor2='failed=[]'
assert source.count(anchor2)==1
source=source.replace(anchor2,"""
def stdio_hash(folder):
    root=t.base_case(folder)
    tool=folder/'peer'
    tool.write_text('#!'+str(Path(sys.executable).resolve())+chr(10)+peer_source)
    tool.chmod(0o700)
    t.confirm(root,'mcp-add','other','stdio',tool,folder,'--local',rev=1)
    t.confirm(root,'mcp-add','custom','http','https://example.invalid/custom','none',rev=2)
    def snapshot():
        with t.owner(root) as (db,_):
            server=next(s for s in t.request(db,'mcp.list')['servers'] if s['serverName']=='other')
        print('STDIO',server)
        return server,cmd(root,'mcp-show','other')['server']['configurationHash']
    before,old=snapshot()
    swift(root,'allowOnly',15000,16384,1048576,2097152,131072)
    after,new=snapshot()
    assert before==after and old!=new
    cmd(root,'mcp-enable','other',old,rev=4,code=64)
    assert snapshot()==(after,new)
    t.confirm(root,'mcp-enable','other',new,rev=4)
    assert cmd(root,'mcp-show','other')['server']['enabled']
    assert not (folder/'trace').exists()
    print('OBSERVED stdio unchanged, old hash refused 64, fresh accepted, no launch')
def diagnosis(folder):
    isolation(folder,True)
def isolation(folder,diagnose=False):
    root=t.base_case(folder)
    first=[105,299,9199,15151,1717]
    second=[123,789,9919,12345,8193]
    for rev,name,values in [(1,'other',first),(3,'custom',second)]:
        t.confirm(root,'mcp-add',name,'http','https://example.invalid/'+name,'none',rev=rev)
        t.confirm(root,'mcp-limits',name,*values,rev=rev+1)
    def snapshot():
        with t.owner(root) as (db,_):
            item=next(s for s in t.request(db,'mcp.list')['servers'] if s['serverName']=='other')
        receipt=cmd(root,'mcp-show','other')['server']
        raw=json.dumps(item,separators=(',',':')).replace('/',chr(92)+'/').encode()
        print('RAW',raw,hashlib.sha256(raw).hexdigest())
        return item,receipt,raw
    before,saved,raw=snapshot()
    swift(root,'allowOnly',*second)
    swift(root,'editLimits',*second,*first)
    swift(root,'readLimits',*first)
    current=cmd(root,'mcp-show','custom')
    assert current['revision']==7 and current['server']['allowedTools']==['local_check']
    after,receipt,encoded=snapshot()
    assert before==after
    print('PASS H13 identical full C server values',list(before)==list(after))
    if diagnose:
        for data,metadata in [(raw,saved),(encoded,receipt)]:
            assert hashlib.sha256(data).hexdigest()==metadata['configurationHash']
        assert raw!=encoded and saved['configurationHash']!=receipt['configurationHash']
        print('OBSERVED different serialization and hash, equal stored fields')
        return
    assert receipt==saved
    print('PASS H13 second server unchanged and edited allowlist retained')
"""+anchor2)
exec(compile(source,'mac2-expanded-cross.py','exec'))
