"""比较生产写者和外部 SQLite 连接关闭后只读入口的行为。只在本次临时目录创建合成库。"""
from pathlib import Path
from contextlib import closing
import hashlib, json, os, subprocess, sys, tempfile

assert sys.platform=='darwin' and sys.flags.isolated and __debug__
repo=Path(__file__).resolve().parents[2]
lead=repo/'reports/q23/lead'
from os import getuid
from pwd import getpwuid
bundle=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents")
os.umask(0o077)
out=Path(tempfile.mkdtemp(prefix='mac3-read.',dir=repo/'reports/q23/knowledge'))
print(out,flush=True)
os.chdir(out)
for name in ['home','tmp']: Path(name).mkdir()
os.environ.update(HOME=str(out/'home'),CFFIXED_USER_HOME=str(out/'home'),TMPDIR=str(out/'tmp'))
sys.stdout=sys.stderr=(out/'run.log').open('x',buffering=1)
os.dup2(sys.stdout.fileno(),2)
cli=bundle/'MacOS/dunlin'
lib=repo/'build/q23-e/libdunlin-test.dylib'
def check():
    lines=[]
    for ready,base in [('mac3.ready',bundle),('sdk5.ready',repo)]:
        for raw in (lead/ready).read_text().splitlines():
            h,_,path=raw.partition('  ')
            if len(h)==64:
                assert hashlib.sha256((base/path).read_bytes()).hexdigest()==h
                lines.append(raw)
    assert len(lines)==5
    for p in [Path(__file__),repo/'tests/cli_desktop_knowledge.py',repo/'tests/desktop_fixture_sqlite.py',repo/'desktop/reader.c',repo/'desktop/identity_access.inc']:
        lines.append(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+str(p))
    return '\n'.join(lines)+'\n'
start=check()
Path('start.sha').write_text(start)
sys.argv[1:]=[str(cli),str(lib)]
sys.path.insert(0,str(repo/'tests'))
import cli_desktop_knowledge as kb
root=kb.seed(out)
kb.invoke(root,'--stdin','knowledge-import','doc','Book','global',body=b'orchid')
def files():
    return [(x.name,x.stat().st_size) for x in sorted(root.glob('conversations.sqlite*'))]
def observe(stage):
    print(stage,files(),hashlib.sha256((root/"conversations.sqlite").read_bytes()).hexdigest())
    cmd=kb.command(root,['knowledge-graph-incoming','doc','partOf','100'],'local')
    proc=subprocess.run(cmd,capture_output=True,timeout=15)
    print(cmd,proc.returncode,proc.stdout,proc.stderr,files())
    assert not proc.stderr
    raw=kb.sdk.dc_read_identity_knowledge(os.fsencode(root),b'local',b'{"op":"graph.incoming","id":"doc","type":"partOf"}')
    assert raw
    try: reply=json.loads(kb.C.string_at(raw))
    finally: kb.sdk.dc_free(raw)
    print('SDK',reply,files())
    if proc.returncode==0:
        assert [r['id'] for r in json.loads(proc.stdout)['rows']]==['doc:chunk:0']
        assert reply['ok'] and [r['id'] for r in reply['data']]==['doc:chunk:0']
    else:
        assert proc.returncode==69 and reply['error']=='identity_storage_error'
    return proc.returncode
assert observe('product')==0
for mode in ('select','write'):
    with closing(kb.fixture_connect(root/'conversations.sqlite')) as db,db:
        assert db.execute("SELECT value FROM knowledge_meta WHERE key='owner'").fetchone()==('local',)
        if mode=='write':
            db.execute("INSERT INTO graph_edges(source,type,target,owner) VALUES('doc','test','doc','local')")
        print('external',mode,db.execute('PRAGMA journal_mode').fetchone(),files())
    digest=hashlib.sha256((root/'conversations.sqlite').read_bytes()).digest()
    code=observe('external-close-'+mode)
    assert code==69 and len(files())==1
    # 不重绑身份，仅通过正式公共接口打开和关闭写者。
    with kb.store(root) as store:
        assert kb.request(kb.sdk.dc_identity_knowledge_call,store,'graph.get',id='doc')['owner']=='local'
    assert observe('reopened')==0
    print('same main bytes',digest==hashlib.sha256((root/'conversations.sqlite').read_bytes()).digest())
    print('RESULT external-close',mode,code,'reopened',0)
end=check()
Path('end.sha').write_text(end)
assert end==start
print('exit=0')
