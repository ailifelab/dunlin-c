"""原包两端轮流持有私有库，限制向量服务只接收合成文本。"""
from pathlib import Path
import sys, subprocess
from contextlib import closing
sys.path.insert(0,str(Path(__file__).resolve().parent))
from fixture import cli, kb, root, endpoint, excerpt

cli('--stdin','knowledge-import','doc','PRIVATE_TITLE','global',body=b'orchid')
_,sha,_=excerpt.source(root)
cli('--stdin','knowledge-memory-from','m','local','fact','global','chat','0',sha,body=b'PRIVATE_TEXT')
with closing(kb.fixture_connect(root/'conversations.sqlite')) as db,db:
    ids=[f'n{i:03}' for i in range(101)]
    db.executemany("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) "
                   "SELECT ?,owner,kind,scope,scope_id,name,body FROM graph_nodes WHERE id='m'",[(i,) for i in ids])
    db.execute("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) VALUES('hidden','other','document','global','','PRIVATE','{}')")
    db.executemany("INSERT INTO graph_edges(source,type,target,owner) VALUES(?,'peer',?,'local')",
                   [(i,'doc') for i in ids+['hidden']]+[('doc',i) for i in ids+['hidden']])
# 合成边写入后按桌面写者流程重新打开并核对身份，再启动只读命令。
with kb.store(root) as store:
    assert kb.sdk.dc_bind_identity(store,b"local")
    assert kb.request(kb.sdk.dc_identity_knowledge_call,store,"graph.get",id="doc")["owner"]=="local"
for cmd in ('knowledge-graph-incoming','knowledge-graph-neighbors'):
    assert [r['id'] for r in cli(cmd,'doc','peer','100')['rows']]==ids[:100]
with endpoint() as s:
    subprocess.run([sys.argv[3],'--data-dir',str(root),str(s.server_port)],timeout=45,check=True)
    assert len(s.received)==2 and all(x[1]=='Bearer fixture' and 'orchid' in str(x[2]) for x in s.received)
assert cli('knowledge-index-settings')['requiresBearer'] is True
assert cli('knowledge-get','newdoc')['bytes']==6
assert cli('--revision','2','knowledge-memory-read','m',tty=True,reveal=True)['text']=='海港\nbeacon'
print('PASS native to CLI reopened protected index, new document and multiline memory')
