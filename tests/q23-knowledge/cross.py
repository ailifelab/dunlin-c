"""两端各自创建、读回、拒绝和清理。独立进程持有独立业务库。"""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from fixture import cli, gui, kb, node, root, excerpt, endpoint


def documents():
    text = '海港 lantern\r\n原文🙂'
    assert gui('add', id='empty')['blocked']
    assert gui('add', id='large', text='x'*262145)['blocked']
    assert gui('add', id='limit', text='a'*262144)['done']
    assert cli('knowledge-get','limit')['bytes']==262144
    cli('--revision','1','knowledge-remove','limit',tty=True)
    gui('add', id='unknown', text=text, project='missing', reject=True)
    assert gui('add', id='file', text=text)['done']
    gui('add', id='file', text='bad', reject=True)
    assert cli('knowledge-get','file')['bytes']==len(text.encode())
    assert cli('--revision','1','knowledge-read','file',tty=True,reveal=True)['text']==text
    cli('--stdin','knowledge-import','second','Book','global',body=b'beacon')
    assert set(gui('list')['rows'])=={'file','second'}
    assert gui('read',node=node('second'))['document']=='beacon'
    old, chunk = node('file'), node('file:chunk:0')
    assert gui('read',node=chunk)['document']==text
    assert gui('search',query='lantern')['hits'][0]==chunk['id']
    gui('reindex',node=old)
    assert cli('knowledge-search','global','lantern')['rows'][0]['id']==chunk['id']
    assert gui('move',node=old,project='proj')['done']
    assert cli('knowledge-get','file')['scopeID']=='proj'
    gui('move',node=old,project='proj',reject=True)
    gui('remove',node=old,reject=True)
    gui('read',node=old,reject=True)
    gui('read',node=chunk,reject=True)
    assert not gui('search',query='lantern')['hits']
    assert gui('search',query='lantern',project='proj')['hits'][0]==chunk['id']
    assert gui('read',node=node(chunk['id']))['document']==text
    assert cli('--revision','2','knowledge-move','file','global',tty=True)['revision']==3
    assert gui('remove',node=node('file'))['done']
    cli('knowledge-get','file',code=1)
    assert cli('--revision','1','knowledge-remove','second',tty=True)['removed']
    assert not gui('list')['rows']
    with kb.store(root) as db:
        work = root.parent/'proj2'
        work.mkdir()
        kb.request(kb.sdk.dc_workspace_request, db, 'projects.create', id='proj2', name='二', path=str(work),
                   model='',policy='noTools',context=[],instructions='',bookmark='')
    cli('--stdin','knowledge-import','moved','Move','project:proj',body=b'ross')
    assert gui('move',node=node('moved'),project='proj2')['done']
    assert not cli('knowledge-search','project:proj','ross')['rows']
    assert cli('knowledge-search','project:proj2','ross')['rows'][0]['id']=='moved:chunk:0'
    assert gui('remove', node=node('moved'))['done']
    print('PASS F01 global/project/duplicate/stale/delete and F02 source revocation')
    with kb.store(root) as db:
        for j in range(23):
            kb.request(kb.sdk.dc_identity_knowledge_call,db,'knowledge.add',id=f'd{j}',
                       name='sample',scope='global',scopeID='',text='island')
    page = gui('search',query='island')
    cmd = ('knowledge-search','global','island')
    first = cli(*cmd)
    assert len(page['hits'])==20 and page['hits']==[r['id'] for r in first['rows']]
    tail = gui('search',first['next'],query='island')
    assert len(tail['hits'])==3 and tail['hits']==[r['id'] for r in cli(*cmd,page['cursor'])['rows']]
    gui('search',page['cursor'],query='unknown',reject=True)
    gui('search',page['cursor'],query='island',project='proj',reject=True)
    gui('reindex',node=node('d0'))
    gui('search',page['cursor'],query='island',reject=True)
    cli(*cmd,first['next'],code=1)
    print('PASS F02 cross cursors 20+3, invalid scope/query and invalidation after reindex')


def memories():
    quote, sha, _ = excerpt.source(root)
    assert 'reader' in gui('register')['subjects']
    assert 'reader' in [r['id'] for r in cli('knowledge-memory-subjects')['subjects']]
    for item, keep in [('keep','yes'),('drop','no')]:
        assert gui('save',id=item,text='signal',sha=sha,subject='reader',keep=keep)['done']
        assert cli('knowledge-memory-get',item)['independent']==(keep=='yes')
    gui('save',id='bad',text='x'*4097,reject=True)
    gui('save',id='bad',sha='0'*64,text='x',reject=True)
    gui('save',id='bad',subject='absent',text='x',reject=True)
    cli('knowledge-memory-get','bad',code=1)
    cli('--stdin','knowledge-memory-from','third','reader','fact','global','chat','0',sha,body=b'signal')
    edges = cli('knowledge-graph-neighbors','keep','derivedFrom')['rows']
    assert len(edges)==1 and edges[0]['kind']=='evidence'
    for item in ('third','keep','drop'):
        assert gui('edges',node=node(item))['edges']==[edges[0]['id']]
    assert not cli('knowledge-graph-neighbors',edges[0]['id'],'derivedFrom')['rows']
    print('PASS F05 Swift derivedFrom and CLI metadata share one source, reverse empty')
    search = dict(mode='memory',query='signal')
    assert not gui('search',**search)['hits']
    old=node('keep')
    assert gui('status','confirmed',node=old,mode='memory')['done']
    gui('status','rejected',node=old,mode='memory',reject=True)
    assert cli('knowledge-memory-search','global','signal')['rows'][0]['id']=='keep'
    gui('policy','off',mode='memory')
    assert not cli('knowledge-memory-source','chat')['enabled']
    assert not gui('search',**search)['hits']
    gui('save',id='blocked',text='signal',sha=sha,reject=True)
    assert cli('knowledge-memory-source','chat','resume',tty=True)['enabled']
    assert gui('policy',mode='memory')['learning']
    assert gui('search',**search)['hits']==['keep']
    fixed='海港\n\nyes\nbeacon'
    assert gui('save',node=node('keep'),text=fixed)['done']
    row=cli('--revision','3','knowledge-memory-read','keep',tty=True,reveal=True)
    assert row['text']==fixed and row['status']=='confirmed'
    cli('--revision','3','knowledge-memory-edit','keep',tty=True,edit=b'revised')
    assert 'revised' in gui('list',mode='memory')['texts']
    assert gui('save',id='past',text='expired',expire='yes')['done']
    cli('--revision','1','knowledge-memory-set','past','confirmed',tty=True)
    assert not gui('search',query='expired',mode='memory')['hits']
    gui('status','rejected',node=node('past'),mode='memory')
    assert cli('knowledge-memory-get','past')['status']=='rejected'
    assert gui('remove',node=node('past'),mode='memory')['done']
    cli('knowledge-memory-get','past',code=1)
    print('PASS F04 proposed/confirmed/rejected/expired, policy pause/resume, edit preserved status and remove')
    with kb.store(root) as db:
        assert kb.sdk.dc_bind_identity(db,b'local') and kb.sdk.dc_delete_chat(db,b'chat')
    for item in ('drop','third'):
        cli('knowledge-memory-get',item,code=1)
    assert gui('list',mode='memory')['rows']==['keep']
    saved=node('keep')
    assert saved['sourceHash']==sha and saved['body']['sourceQuote']==quote
    assert gui('edges',node=saved)['edges']==[edges[0]['id']]
    print('PASS F03 and F05 linked removed, independent quote and evidence retained')


def index():
    with endpoint() as s:
        port=str(s.server_port)
        assert not gui('enable',port=port,dimensions='4097')['valid']
        assert not cli('knowledge-index-settings')['enabled']
        assert gui('enable',port=port)['enabled']
        assert cli('knowledge-index-settings')['port']==int(port)
        assert gui('pause','on')['paused']
        assert cli('knowledge-index-status')['paused']
        cli('knowledge-index-resume',tty=True)
        assert not gui('settings')['paused']
        assert gui('quota','0')['invalid'] and gui('quota','4294967297')['invalid']
        assert gui('quota','12345')['quota']==12345
        assert cli('knowledge-index-settings')['quota']==12345
        cli('knowledge-index-quota','8192',tty=True)
        assert gui('usage')['quota']==8192
        cli('--stdin','knowledge-import','doc','Book','global',body=b'harbor')
        s.dims=3
        assert not gui('tick')['published']
        assert cli('knowledge-index-status')['pending']==1
        cli('knowledge-index-tick',tty=True,code=1)
        s.dims=2
        assert gui('poll')['pending']==0
        assert cli('knowledge-search-local','global','unmatched',tty=True)['retrieval']=='hybrid'
        assert gui('search',query='unmatched')['hybrid']
        assert gui('quota','1')['over']
        assert cli('knowledge-index-settings')['bytes']>0
        gui('quota','8192')
        assert gui('remove',node=node('doc'))['done']
        assert gui('sweep')['bytes']==0
        assert cli('knowledge-index-settings')['bytes']==0
        assert '重置' in gui('rebuild')['message']
        print('PASS F06 dimensions, quota, pause/resume, sweep, rebuild and F07 query, wrong dimensions')
        assert gui('disable')['enabled'] is False
        cli('knowledge-index-enable','fixture','r1',port,'2','ipv4','bearer',tty=True)
        cli('--stdin','knowledge-import','again','Book','global',body=b'golden')
        s.received.clear()
        assert not gui('tick')['published'] and not s.received
        s.status=401
        assert not gui('tick',auth='wrong')['published']
        assert not gui('search',query='golden',auth='wrong')['hybrid']
        assert s.received and all(r[1]=='Bearer wrong' for r in s.received)
        assert cli('knowledge-index-status')['pending']==1
        s.received.clear()
        s.status=200
        assert gui('tick',auth='fixture')['published']
        assert gui('search',query='unmatched',auth='fixture')['hybrid']
        assert len(s.received)==2 and all(r[1]=='Bearer fixture' for r in s.received)
        s.received.clear()
        assert gui('save',id='memo',text='narwhal',keep='yes')['done']
        assert not gui('tick',auth='fixture')['published'] and not s.received
        cli('--revision','1','knowledge-memory-set','memo','confirmed',tty=True)
        assert gui('poll',auth='fixture')['pending']==0
        found=gui('search',mode='memory',query='unmatched',auth='fixture')
        assert found['hits']==['memo'] and found['hybrid']
        assert [r[2]['input'] for r in s.received]==['narwhal','unmatched']
        assert all(r[1]=='Bearer fixture' for r in s.received)
        print('PASS F07 Swift no transfer for proposed, authenticated memory recall after CLI confirmation')
        print('PASS F07 protected missing/401/success without anonymous retry')
    assert not gui('search',query='golden',auth='fixture')['hybrid']
    cli('knowledge-index-enable','fixture','r1',port,'2','ipv4','anonymous',tty=True)
    assert cli('knowledge-search-local','global','golden',tty=True)['retrieval']=='lexical_fallback'
    print('PASS F07 unavailable loopback lexical fallback')


{'docs':documents,'memory':memories,'index':index}[sys.argv[4]]()
