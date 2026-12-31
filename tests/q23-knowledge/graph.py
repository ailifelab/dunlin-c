"""在临时库加入多目标边、错误父节点与跨范围边，读操作全部由应用层发出。"""
import json, subprocess
from pathlib import Path
import sys
from contextlib import closing
sys.path.insert(0,str(Path(__file__).resolve().parent))
from fixture import kb, root, gui, cli, excerpt


def browse(item, edge, direction='out', limit=33, **options):
    result=gui('graph',direction,id=item,query=edge,dimensions=str(limit),**options)
    assert 'PRIVATE_' not in json.dumps(result)
    return result


for item, scope in [('doc','global'),('same','global'),('foreign','project:proj')]:
    with kb.store(root) as db:
        kb.request(kb.sdk.dc_identity_knowledge_call,db,'knowledge.add',id=item,
                   name='PRIVATE_FIELD',text='PRIVATE_TEXT',scope=scope.split(':')[0],scopeID=scope.partition(':')[2])
_, sha, _=excerpt.source(root)
for item in ('m1','m2'):
    cli('--stdin','knowledge-memory-from',item,'local','fact','global','chat','0',sha,body=b'PRIVATE_TEXT')
evidence=cli('knowledge-graph-neighbors','m1','derivedFrom')['rows'][0]['id']
with closing(kb.fixture_connect(root/'conversations.sqlite')) as db, db:
    db.executemany("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) "
                   "SELECT ?,owner,kind,scope,scope_id,name,body FROM graph_nodes WHERE id='m1'",
                   [(f'n{i:03}',) for i in range(101)])
    db.execute("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) VALUES"
               "('rel','local','relationship','global','','PRIVATE_FIELD',?)",
               (json.dumps(dict(source='left',target='right',type='mentor',evidenceID='PRIVATE_FIELD')),))
    db.execute("INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body) VALUES"
               "('hidden','other','document','global','','PRIVATE_FIELD','{}')")
    pairs=[('doc:chunk:0','partOf','same'),('doc','related','foreign'),('doc','related','same'),
           ('doc','related','hidden'),('doc','extra','m1'),('doc','extra','rel')]
    pairs += [('doc','peer',f'n{i:03}') for i in range(101)]
    pairs += [(f'n{i:03}','reverse','doc') for i in range(101)]
    pairs += [(f'n{i:03}','exact','doc') for i in range(100)]
    pairs += [(f'n{i:03}','peer','doc') for i in range(101)]
    pairs += [('hidden','peer','doc'), ('foreign','peer','doc')]
    db.executemany("INSERT INTO graph_edges(source,type,target,owner) VALUES(?,?,?,'local')",pairs)
    db.execute("INSERT OR IGNORE INTO graph_edges(source,type,target,owner) VALUES('n000','peer','doc','local')")
    assert db.execute("SELECT count(*) FROM graph_edges WHERE source='n000' AND type='peer' AND target='doc'").fetchone()==(1,)
    db.execute("INSERT INTO graph_edges(source,type,target,owner) VALUES('rel','peer','doc','other')")
assert browse('doc:chunk:0','partOf')['pages']==[['doc']]
assert browse('doc','partOf')['pages']==[]
assert browse('doc','related')['pages']==[['same']]
assert browse('m1','derivedFrom')['pages']==[[evidence]]
assert 'left → mentor → right' in browse('doc','extra')['labels'][-1]
for item, edge in [('missing','peer'),('hidden','related'),('doc','bad type'),('','related')]:
    browse(item,edge,reject=True)
for n in (0,101):
    browse('doc','peer',limit=n,reject=True)
pages=browse('doc','peer')
assert pages['capped'] and list(map(len,pages['pages']))==[33,33,33,1]
cursor=[]
for ids in pages['pages']:
    reply=cli('knowledge-graph-neighbors','doc','peer','33',*cursor)
    assert [r['id'] for r in reply['rows']]==ids and reply['hostLimitReached']
    cursor=[reply['next']] if reply['hasMore'] else []
assert not cursor
original=kb.cli
try:
    kb.cli=sys.argv[4]
    baseline=cli('knowledge-graph-neighbors','doc','peer','33')
finally:
    kb.cli=original
assert baseline==cli('knowledge-graph-neighbors','doc','peer','33')
assert 'knowledge-graph-incoming' in subprocess.check_output([kb.cli,'--json','help'],text=True)
print('PASS original Xcode outgoing response including cursor unchanged and new help available')
print('PASS same owner and scope, correct parent, typed metadata, no raw text, 33+33+33+1 matches Command')
assert browse('doc','partOf','in')['pages']==[['doc:chunk:0']]
assert browse('same','partOf','in')['pages']==[['same:chunk:0']]
assert browse('foreign','related','in')['pages']==[]
assert browse(evidence,'derivedFrom','in',1)['pages']==[['m1'],['m2']]
incoming=browse('doc','reverse','in')
assert incoming['capped'] and incoming['pages']==pages['pages']
inc='knowledge-graph-incoming'
near='knowledge-graph-neighbors'
for args in [(),('doc',),('doc','bad type'),('doc','peer','0'),('doc','peer','101'),
             ('doc','peer','1','bad'),('doc','peer','1','0'*64,'extra')]:
    cli(inc,*args,code=64)
for item in ['missing','hidden']:
    cli(inc,item,'peer',code=1)
assert not cli(inc,'doc','unknown')['rows'] and not browse('doc','unknown','in')['pages']
assert not cli(inc,'foreign','related')['rows']
assert not cli(inc,'doc','related')['rows']
assert not browse('doc','related','in')['pages']
assert browse('doc','extra',limit=1)['pages']==[['m1'],['rel']]
assert [x['id'] for x in cli(inc,'same','partOf')['rows']]==['same:chunk:0']
assert [x['id'] for x in cli(inc,'doc','partOf')['rows']]==['doc:chunk:0']
assert len(cli(inc,'doc','peer')['rows'])==25
assert browse('doc','exact','in',100)['pages']==[sum(pages['pages'],[])]
for edge in ['exact','peer']:
    result=cli(inc,'doc',edge,'100')
    assert result['direction']=='incoming' and result['hostLimit']==100 and result['hostLimitReached']
    assert not result['hasMore'] and 'next' not in result
    assert [r['id'] for r in result['rows']]==sum(pages['pages'],[])
fwd=cli(near,'doc','peer','33')
rev=cli(inc,'doc','peer','33')
assert fwd['rows']==rev['rows'] and fwd['next']!=rev['next']
cli(inc,'doc','peer','33',fwd['next'],code=1)
cli(near,'doc','peer','33',rev['next'],code=1)
cli(inc,'doc','reverse','33',rev['next'],code=1)
cli(inc,'same','peer','33',rev['next'],code=1)
with kb.catalog(root), kb.store(root):
    for ids in pages['pages']:
        assert [r['id'] for r in rev['rows']]==ids
        if rev['hasMore']:
            rev=cli(inc,'doc','peer','33',rev['next'])
assert not rev['hasMore']
print('PASS incoming CLI, unknown edge, malformed/unknown root, duplicate, 100/101, direction/root/type cursor and read beside writer')
cursor=cli(inc,evidence,'derivedFrom','1')['next']
assert browse('doc','extra',limit=1,text='remove')['staleRejected']
cli(inc,evidence,'derivedFrom','1',cursor,code=1)
assert [r['id'] for r in cli(inc,evidence,'derivedFrom')['rows']]==['m2']
kb.switch(root,'other')
cli(inc,'doc','peer',code=69)
cli(inc,'doc','peer',identity='other',code=1)
kb.switch(root,'local')
assert browse(evidence,'derivedFrom','in')['pages']==[['m2']]
assert browse('doc','extra')['pages']==[['rel']]
print('PASS inbound direction, paging bound, stale page after deletion, surviving shared evidence')
