"""同一绑定重存前后都应维持显式保护方式。"""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from fixture import cli, gui, endpoint

with endpoint() as s:
    port = str(s.server_port)
    cli('--stdin', 'knowledge-import', 'doc', 'Book', 'global', body=b'orchid')
    cli('knowledge-index-enable', 'fixture', 'r1', port, '2', 'ipv4', 'bearer', tty=True)
    before = cli('knowledge-index-settings')
    assert before['requiresBearer']
    assert not gui('tick')['published']
    gui('search', query='orchid')
    assert not s.received
    form = gui('resave')
    assert form['previousBearer'] and form['enabled'] and form['valid']
    after = cli('knowledge-index-settings')
    for field in ('port','wireModel','version','dimensions','generation','ipv6'):
        assert before[field]==after[field]
    poll = gui('poll', reject=after.get('requiresBearer') is True)
    step = gui('tick')
    gui('search', query='orchid')
    print('before, after, published, wire count', before.get('requiresBearer'), after.get('requiresBearer'),
          step['published'], len(s.received))
    assert after.get('requiresBearer') is True and not s.received and not step['published'] and poll['pending']==1
    print('PASS mandatory bearer survives form reload, pending retained, no outgoing request')
    assert gui('poll',auth='fixture')['pending']==0
    assert gui('search',query='orchid',auth='fixture')['hybrid']
    assert len(s.received)==2 and all(item[1]=='Bearer fixture' for item in s.received)
    s.received.clear()
    gui('resave','anonymous')
    assert cli('knowledge-index-settings')['requiresBearer'] is False
    gui('disable')
    gui('resave')
    assert cli('knowledge-index-settings')['requiresBearer'] is False
    assert gui('search',query='orchid',auth='fixture')['hybrid']
    assert len(s.received)==1 and s.received[0][1] is None
    gui('resave','bearer')
    assert cli('knowledge-index-settings')['requiresBearer'] is True
    gui('search',query='orchid')
    assert len(s.received)==1
    print('PASS explicit anonymous retained across disable and re-enable, token not sent, explicit bearer restored')
