from pathlib import Path
import subprocess as sp,sys,os,json,traceback,hashlib
sys.path.insert(0,str(Path('tests').resolve()))
import cli_desktop_tools as t
from desktop_catalog_bundle_fixture import create_artifact,signed,signer
host=sys.argv[3]
original=t.command
def cmd(root,*args,**kw):
    print("CLI",args,"revision",kw.get("rev"),"expected",kw.get("code",0))
    r=original(root,*args,**kw)
    print("REPLY",json.dumps(r,ensure_ascii=False)[:1350])
    return r
t.command=cmd
def swift(root,action,*args):
    print("Swift",action,*args)
    sp.run([host,str(root),action,*map(str,args)],cwd=root.parent,timeout=50,check=True)
def skills(folder):
    root=t.base_case(folder)
    path=t.local_skill(folder,"one")
    work=folder/'work'
    work.mkdir(mode=0o700)
    with t.owner(root) as (db,_):
        t.request(db,'projects.create',id='p',name='Owned',path=str(work),model='',instructions='',policy='ask',context=[])
        assert t.sdk.dc_add_chat(db,b'q',b'Owned',os.fsencode(work))
    r=t.confirm(root,'skill-import',path)
    ref=(r['source'],'one')
    t.confirm(root,'skill-enable',*ref,'1.0.0')
    swift(root,'scopes',t.local_skill(folder,'two'))
    chat=cmd(root,'skill-show',*ref,'chat','q')['skill']
    assert chat['enabled'] and chat['origin']=='project'
    manifest=path/'SKILL.md'
    manifest.write_text(manifest.read_text().replace("1.0.0","2.0.0"))
    swift(root,'version')
    assert cmd(root,'skill-show',*ref)['skill']['version']=='2.0.0'
    assert cmd(root,'skill-show',*ref,'project','p')['skill']['version']=='1.0.0'
def catalog(folder):
    root=t.base_case(folder)
    from desktop_catalog_bundle_fixture import create_archive
    spec=dict(kind='skill',packageId='owned-book',version='1.0.0',engines=dict(dunlin='desktop@1'),platforms=['macos'],architectures=['arm64'],capabilities=[],dependencies=[])
    entry,archive=create_archive('https://example.invalid/offline',spec,{'SKILL.md':b'---\nname: owned-book\nversion: 1.0.0\n---\nOwned fixture.\n','owned.txt':b'z'*880000})
    print('H10 Swift input',len(archive),t.digest(archive))
    assert len(archive)>1048576
    with t.owner(root) as (db,_):
        for req in [dict(op='catalog.add',id='owned',url='https://example.invalid/index',title='Fixture',publicKey=signer.public),
                    dict(op='catalog.verify',id='owned',envelope=signed(1,[entry]))]:
            t.data(t.sdk.dc_catalog_call(db,t.encode(req),None))
    plan=cmd(root,'skill-plan','owned','owned-book','1.0.0')
    path=folder/'package'
    path.write_bytes(archive)
    assert t.digest(archive)==plan['items'][0]['digest']
    swift(root,'catalog',path,plan['planDigest'])
    r=cmd(root,'skill-show','catalog:owned','owned-book')['skill']
    assert r['enabled'] and r['version']=='1.0.0'
def drafts(folder):
    root=t.base_case(folder)
    with t.loopback() as peer:
        create=t.draft_fixture(folder,root,peer)
        with t.owner(root) as (db,_):
            model=dict(id='proposer',name='Owned',endpoint=peer.url+'/v1',model='owned-proposal',
                       maxOutput=2048,protocolName='chat',systemPrompt='PRIVATE_PROMPT',authentication='none')
            revision=t.request(db,'config.save',revision=0,models=[model],providers=[])['revision']
        peer.answer=json.dumps(dict(title='Owned suggestion',applicability='Owned scope',steps=['Owned step'],
                                    checks=['Verify'],redactions=['PRIVATE_note']))
        swift(root,'draft',create[2],create[3],revision)
        assert len(peer.models)==2 and not peer.models[-1].get('tools') and b'PRIVATE_PROMPT' not in t.encode(peer.models[-1])
    draft,=cmd(root,'skill-draft-list')['items']
    assert draft['approved']
    raw=(folder/'shared.json').read_bytes()
    package=json.loads(raw)
    assert b'PRIVATE_' not in raw and draft['id'].encode() not in raw and set(package)=={'format','digest','content'}
    assert cmd(root,'skill-shared-preview',body=raw)['digest']==package['digest']
    recipient=folder/'recipient'
    recipient.mkdir(mode=0o700)
    other=t.base_case(recipient)
    pub=package['content']
    review=cmd(root,'skill-share-preview',draft['id'],rev=draft['revision'],body=t.encode(pub))
    exported=cmd(root,'skill-share-export',draft['id'],review['reviewDigest'],'confirm-export',rev=draft['revision'],body=t.encode(pub))['package']
    assert exported==package
    (recipient/'shared.json').write_bytes(t.encode(exported))
    bad=recipient/'bad'
    bad.write_bytes(t.encode(dict(exported,digest=t.zero)))
    swift(other,'recipient',bad,exported['digest'])
    row,=cmd(other,'skill-list')['skills']
    assert not row['enabled'] and row['source']=='shared:'+exported['digest']
    assert not cmd(other,'skill-draft-list')['items']
    swift(root,'uninstall')
    assert not cmd(root,'skill-list')['skills']
    audit=cmd(root,'skill-draft-show',draft['id'])
    assert audit['approved'] and not audit['installed']
def suggestion(folder):
    root=t.base_case(folder)
    saved=t.confirm(root,'skill-import',t.local_skill(folder,'owned'))
    t.confirm(root,'skill-enable',saved['source'],'owned','1.0.0')
    work=folder/'work'; work.mkdir(mode=0o700)
    with t.loopback() as peer,t.owner(root) as (db,_):
        assert t.sdk.dc_add_chat(db,b'source',b'owned',os.fsencode(work))
        peer.action='read_skill_resource',dict(source=saved['source'],package='owned',path='PRIVATE_resource.txt')
        config=t.encode(dict(base_url=peer.url+'/v1',model='fixture',protocol='chat',desktop_tools='ask',stream=False))
        assert t.take(t.sdk.dc_run(db,b'source',config,b'Inspect the synthetic skill resource',None))['status']=='completed'
    r=cmd(root,'skill-suggest','source')
    swift(root,'accept',r['turnHash'])
    assert not cmd(root,'skill-suggest','source')['available']
    assert not cmd(root,'skill-draft-list')['items'][0]['approved']
def server(folder):
    root=t.base_case(folder)
    tool=folder/'peer'
    tool.write_text('#!'+str(Path(sys.executable).resolve())+'\n'+peer_source)
    tool.chmod(0o700)
    trace=folder/'trace'
    mode=folder/'mode'
    mode.write_text('ok')
    swift(root,'server',tool)
    assert not trace.exists()
    cfg=cmd(root,'mcp-show','owned')['server']
    assert cfg['allowedTools']==['local_check'] and cfg['toolResultBytes']==32768
    live=t.confirm(root,'mcp-enable','owned',cfg['configurationHash'],rev=2)
    h=live['servers'][0]['configurationHash']
    cmd(root,'mcp-tools',h,rev=3,answer='n',code=1)
    assert not trace.exists()
    print('PASS H14 zero process starts when disabled and after denial')
    swift(root,'probe','ok')
    assert t.confirm(root,'mcp-tools',h,rev=3)['tools'][0]['name']=='local_check'
    for kind,reason in [('slow','超时'),('big','超过')]:
        mode.write_text(kind)
        swift(root,'probe',reason)
        t.confirm(root,'mcp-status',h,rev=3,code=1)
    recorded=trace.read_text().splitlines()
    print('TRACE',recorded)
    assert recorded==['process-start','initialize','notifications/initialized','tools/list']*6
    swift(root,'remove')
    assert cmd(root,'mcp-list')['servers']==[]
def vault(folder):
    root=t.base_case(folder)
    t.confirm(root,'mcp-add','owned','http','https://example.invalid/route','bearer',rev=1)
    swift(root,'vault')
    assert b'q23-owned-value' not in (root/'conversations.sqlite').read_bytes()
    assert cmd(root,'mcp-list')['revision']==2
peer_source='''
import json,sys,time,os
with open('trace','a') as f: print('process-start',file=f)
assert os.environ['ELECTRON_RUN_AS_NODE']=='1' and not os.environ.get('HOME')
for line in sys.stdin:
 q=json.loads(line)
 method=q['method']
 with open('trace','a') as f: print(method,file=f)
 if method=='notifications/initialized':continue
 if method=='initialize':result=dict(protocolVersion='2025-11-25',capabilities=dict(tools={}),serverInfo=dict(name='owned',version='1'))
 elif method=='tools/list':
  mode=open('mode').read()
  if mode=='slow': time.sleep(3)
  result=dict(tools=[dict(name=n,inputSchema=dict(type='object'),description='x'*(1100000 if mode=='big' else 2)) for n in ('local_check','not_selected')])
 else: raise RuntimeError(method)
 print(json.dumps(dict(jsonrpc='2.0',id=q['id'],result=result)),flush=True)
'''
def limits(folder):
    root=t.base_case(folder)
    t.confirm(root,'mcp-add','custom','http','https://example.invalid/unused','none',rev=1)
    t.confirm(root,'mcp-limits','custom',12000,32768,65536,131072,8192,rev=2)
    before=cmd(root,'mcp-show','custom')['server']
    swift(root,'limits')
    after=cmd(root,'mcp-show','custom')['server']
    assert after['toolCallTimeoutMs']==13000
    for key in ('messageBytes','catalogBytes','exposedBytes','toolResultBytes','enabled'):
        assert before[key]==after[key],(key,before[key],after[key])
def precision(folder):
    root=t.base_case(folder)
    keys=['toolCallTimeoutMs','toolResultBytes','messageBytes','catalogBytes','exposedBytes']
    defaults=[15000,16384,1048576,2097152,131072]
    low=[100,256,256,256,256]
    high=[300000,262144,4194304,8388608,1048576]
    custom=[12457,17891,65619,134077,9123]
    alternate=[12345,33111,2030481,2030481,932015]
    t.confirm(root,'mcp-add','custom','http','https://example.invalid/disabled','none',rev=1)
    def cold(expected):
        r=cmd(root,'mcp-show','custom')
        assert [r['server'][k] for k in keys]==expected and not r['server']['enabled']
        swift(root,'readLimits',*expected)
        return r
    cold(defaults)
    t.confirm(root,'mcp-limits','custom',*custom,rev=2)
    snapshot=cold(custom)
    invalid=[]
    for i in range(5):
        for v in (low[i]-1,high[i]+1,'','-1','1.0','1e3',' 500','500 ','５００','00000000500'):
            row=list(custom)
            row[i]=v
            invalid.append(list(map(str,row)))
    invalid.append(['12000','32768','1024','1023','8192'])
    path=folder/'reject.json'
    path.write_text(json.dumps(invalid))
    swift(root,'rejectLimits',*custom,path)
    for args in invalid:
        cmd(root,'mcp-limits','custom',*args,rev=3,code=64)
    cmd(root,'mcp-limits','custom',*high,rev=3,answer='no',code=1)
    cmd(root,'mcp-limits','custom',*high,rev=2,code=69)
    assert cold(custom)==snapshot
    print('PASS 51 invalid rows, decline and stale revision leave identical receipt')
    swift(root,'editLimits',*custom,*alternate)
    assert cold(alternate)['revision']==4
    swift(root,'allowOnly',*alternate)
    check=cold(alternate)
    assert check['revision']==5 and check['server']['allowedTools']==['local_check']
    print('PASS allowlist edit preserves five limits')
    t.confirm(root,'mcp-limits','custom',101,257,rev=5)
    short=[101,257,*alternate[2:]]
    assert cold(short)['revision']==6
    swift(root,'editLimits',*short,*high)
    assert cold(high)['revision']==7
    swift(root,'editLimits',*high,*low)
    assert cold(low)['revision']==8
    t.confirm(root,'mcp-limits','custom',*high,rev=8)
    assert cold(high)['revision']==9
    t.confirm(root,'mcp-limits','custom',*low,rev=9)
    assert cold(low)['revision']==10
    print('PASS CLI and Swift independent bounds, exact bytes and cold reads')
def large(folder):
    from desktop_catalog_bundle_fixture import create_archive
    root=t.base_case(folder)
    assert cmd(root,'skill-catalog')['sources']==[]
    url='https://example.invalid'
    skill=dict(kind='skill',packageId='large',version='1.0.0',engines=dict(dunlin='desktop@1'),platforms=['macos'],architectures=['arm64'],capabilities=[],dependencies=[])
    entry,archive=create_archive(url,skill,{'SKILL.md':b'---\nname: large\nversion: 1.0.0\n---\nOwned fixture.\n','owned.txt':b'z'*880000})
    theme=dict(skill,protocol='dunlin.extension',major=1,packageId='owned-theme',kind='theme',displayName='Owned',engines=dict(dunlin='desktop@1',host='native-theme'),requires=[],theme=dict(scheme='dark',tokens=dict(accent='#7755ff')))
    wrong,wrongfile=create_archive(url,theme,{'dunlin.json':t.encode(theme)})
    def publish(rev):
        with t.owner(root) as (db,_):
            if rev==1:t.data(t.sdk.dc_catalog_call(db,t.encode(dict(op='catalog.add',id='owned',title='Owned',url=url+'/index',publicKey=signer.public)),None))
            t.data(t.sdk.dc_catalog_call(db,t.encode(dict(op='catalog.verify',id='owned',envelope=signed(rev,[entry,wrong]))),None))
    publish(1)
    ref=('owned','large','1.0.0')
    plan=cmd(root,'skill-plan',*ref)
    publish(2)
    plan2=cmd(root,'skill-plan',*ref)
    assert plan['planDigest']!=plan2['planDigest']
    t.confirm(root,'skill-install',*ref,plan['planDigest'],code=69)
    cmd(root,'skill-install-file','owned','owned-theme','1.0.0',t.digest(wrongfile),'confirm-install',body=wrongfile,code=1)
    assert cmd(root,'skill-list')['skills']==[]
    print('SIZE',len(archive),t.digest(archive))
    assert len(archive)>1048576
    saved=cmd(root,'skill-install-file',*ref,t.digest(archive),'confirm-install',body=archive)
    assert not saved['skill']['enabled']
    assert cmd(root,'skill-show','catalog:owned','large')['skill']['versions'][0]['resourceCount']==2
failed=[]
for case in sys.argv[4:]:
    try:
        print('BEGIN',case)
        t.exercise(globals()[case])
        print('OK',case)
    except Exception:
        traceback.print_exc()
        failed.append(case)
print('FAILURES',failed)
sys.exit(bool(failed))
