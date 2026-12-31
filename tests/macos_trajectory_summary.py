"""共享导出边界。验证用户正文、扩展字段和伪造决定不会随摘要泄露。"""
from cli_desktop_history import Fixture, Path, tempfile, json

with tempfile.TemporaryDirectory() as path:
    f = Fixture(Path(path))
    segment = '1' * 32
    with f.writer():
        f.chat('c', 'other')
        with f.sql() as db:
            key, = db.execute("SELECT epoch FROM trace_chat_epochs WHERE chat='c'").fetchone()
        with f.sql('trajectory.sqlite') as db:
            db.execute("INSERT INTO segments(id,chat,run,model,protocol,started,duration,source_start,"
                       "source_end,status,partial,model_attempts) VALUES(?,?,?,'private-model','chat',123,"
                       "456,0,1,'completed',0,1)", (segment, key, 'safe-run'))
            events = [
                ("private-event", dict(allowed=True, text='private-unknown')),
                ("tool.start", dict(grant=88, allowed=True, prompt='private-tool')),
                ("approval.envelope", dict(mode='agent', effectiveMode='request', reviewReason='tool_policy',
                                           forcedReview=True, reason='private-policy')),
                ("model.metrics", dict(input_tokens=10, output_tokens=2, total_tokens=12, text='private-text')),
                ("approval.decision", dict(allowed=False, via='manual', args='private-argument')),
            ]
            db.executemany("INSERT INTO events(id,segment,kind,ms,attempt,body,partial) VALUES(?,?,?,30,1,?,0)",
                           [(2**40+i, segment, k, json.dumps(b)) for i, (k, b) in enumerate(events)])
        def read(**opts):
            return f.read('local', 'trace.export', segment=segment, **opts)
        full = read(chat='c')['data']
        assert 'private-tool' in str(full) and 'private-argument' in str(full)
        assert full == read(chat='c', summaryOnly=False)['data']
        summary = read(chat='c', summaryOnly=True)['data']
        assert 'private-' not in str(summary) and 'body' not in str(summary) and not summary['payloadsIncluded']
        command = f.call('trace-export', 'c', segment)
        assert summary == {k:v for k,v in command.items() if k != 'identity'}
        decision, metrics, envelope, tool, unknown = summary['items']
        assert decision['via'] == 'manual' and not decision['allowed']
        assert metrics['total_tokens'] == 12 and envelope['forcedReview'] and envelope['reviewReason']=='tool_policy'
        assert unknown['kind']=='other' and 'allowed' not in unknown and 'grant' not in tool and 'allowed' not in tool
        assert not read(chat='other', summaryOnly=True)['ok']
        for bad in (None, 1, 0, 'false', {}, []):
            reply = read(chat='c', summaryOnly=bad)
            assert not reply['ok'] and not reply.get('data') and 'private-' not in str(reply)
        for bad in [dict(via='manual\0private'), dict(via='private'), dict(allowed='true'), dict(grant=-1)]:
            with f.sql('trajectory.sqlite') as db:
                db.execute("UPDATE events SET body=? WHERE kind='approval.decision'", (json.dumps(bad),))
            reply = read(chat='c', summaryOnly=True)
            assert not reply['ok'] and not reply.get('data') and 'private-' not in str(reply)
        print('PASS shared Command and desktop summary, scoped chat, explicit detail, forged metadata and invalid modes rejected')
