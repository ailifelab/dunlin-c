"""Exercise the actual Desktop session commit using an isolated owner and model."""
import ctypes as C
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal_tools import Peer
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer
from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p


class SchedulePeer(Peer):
    def do_POST(self):
        self.server.calls += 1
        super().do_POST()


def tick(sdk, db, chat, cfg, now, hooks=None):
    run = sdk.lib.dc_schedule_tick_with_secret
    run.argtypes, run.restype = [P, S, S, C.c_int64, P, S], P
    return sdk.take(run(db, chat.encode(), wire(cfg), now, C.byref(hooks) if hooks else None, b''))


def crash(sdk_path, state, cfg, now):
    sdk = SDK(sdk_path)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db

    @EVENT
    def observed(_, topic, payload):
        if topic == b'chat.commit':
            os._exit(73)

    tick(sdk, db, 'crash', cfg, now, Hooks(None, observed, APPROVE(), CANCEL()))
    raise AssertionError('fixture did not reach the real session commit')


def exercise(sdk, sdk_path, root, peer):
    work, state = root/'work', root/'state'
    work.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    endpoint = 'http://127.0.0.1:{}/v1'.format(peer.server_port)
    cfg = dict(base_url=endpoint, model='owned', protocol='chat', stream=False,
               desktop_tools='ask', desktop_profile_id='owned-profile', desktop_auth='none')
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db

    def create(chat, title, **timing):
        return sdk.get(db, 'schedule.create', chat=chat, title=title,
                       prompt='Owned scheduled instruction', timing=timing)

    def record(chat, row):
        return sdk.get(db, 'schedule.get', chat=chat, id=row['id'])

    def messages(chat):
        return sdk.take(sdk.lib.dc_messages(db, chat.encode()))

    def receipt(chat, row):
        sql = isolated_sqlite.connect(state/'conversations.sqlite')
        try:
            return sql.execute('SELECT revision,occurrence_ms,source_sequence,state FROM session_schedule_receipts'
                               ' WHERE session=? AND id=? ORDER BY occurrence_ms', (chat, row['id'])).fetchall()
        finally:
            sql.close()

    try:
        chats=('cold', 'crash', 'deleted', 'unavailable', 'cancelled', 'effect',
               'retimed', 'legacy-retimed')
        for chat in chats:
            workspace = work/chat
            workspace.mkdir(mode=0o700)
            assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(workspace))
        sdk.get(db, 'config.save', revision=0, providers=[], models=[
            dict(id='owned-profile', name='Owned', model='owned', protocolName='chat',
                 endpoint=endpoint, maxOutput=512, authentication='none')])
        for chat in chats:
            sdk.get(db, 'chats.update', id=chat, field='model', value='owned-profile')
        every = create('cold', 'Owned periodic reminder', kind='every', seconds=60)
        first = create('cold', 'Owned one-shot reminder', kind='after', seconds=1)
        first = sdk.get(db, 'schedule.update', chat='cold', id=first['id'],
                        revision=first['revision'], targetMs=first['targetMs'],
                        title='Owned revised one-shot reminder')
        assert first['revision']==2
        assert sdk.request(db, 'schedule.create', chat='cold', title='Invalid mixed timing',
                           prompt='Owned instruction', timing=dict(kind='at', utcMs=every['targetMs'],
                           timeZone='UTC'))['error']=='schedule_invalid_timing'
        lost = create('crash', 'Owned interruption', kind='every', seconds=60)
        discarded = create('deleted', 'Deleted reminder', kind='after', seconds=1)
        offline = create('unavailable', 'Unavailable workspace', kind='after', seconds=1)
        revoked = create('cancelled', 'Cancelled reminder', kind='after', seconds=1)
        effect = create('effect', 'Owned write proposal', kind='after', seconds=1)
        sdk.get(db, 'permissions.set', chat='effect', mode='full-access')
        sdk.get(db, 'schedule.delete', chat='cancelled', id=revoked['id'], revision=revoked['revision'])
        assert sdk.lib.dc_delete_chat(db, b'deleted')
        (work/'unavailable').rename(work/'moved')
        sdk.lib.dc_close(db)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db and not sdk.lib.dc_open(os.fsencode(state))
        when = every['targetMs'] + 181000
        assert tick(sdk, db, 'deleted', cfg, when)['error']=='schedule_chat_unavailable_or_busy'
        assert not receipt('deleted', discarded)
        assert tick(sdk, db, 'unavailable', cfg, when)['error']=='schedule_chat_unavailable_or_busy'
        assert record('unavailable', offline)['targetMs']==offline['targetMs']
        assert tick(sdk, db, 'cancelled', cfg, when)['error']=='schedule_not_due'
        assert tick(sdk, db, 'cold', dict(cfg, desktop_profile_id='wrong-profile'), when)['error']=='schedule_route_changed'
        sdk.get(db, 'chats.update', id='cold', field='draft', value='Owned pending human message')
        assert tick(sdk, db, 'cold', cfg, when)['error']=='schedule_chat_unavailable_or_busy'
        assert not messages('cold') and not peer.calls
        sdk.get(db, 'chats.update', id='cold', field='draft', value='')

        @CANCEL
        def cancelled(_):
            return 1

        assert tick(sdk, db, 'cold', cfg, when, Hooks(None, EVENT(), APPROVE(), cancelled))['status']=='cancelled'
        assert not messages('cold') and not peer.calls
        peer.proposal = ('create_goal', {'objective':'Attempt to claim human authority'})
        result=tick(sdk, db, 'cold', cfg, when)
        assert result['status']=='completed', result
        assert peer.result['error']=='goal_direct_user_required', peer.result
        start = messages('cold')[0]
        assert start['role']=='user' and start['source']['kind']=='schedule', start
        assert 'Owned periodic reminder' in start['content'] and 'Owned revised one-shot reminder' in start['content']
        assert [x['id'] for x in start['source']['occurrences']]==[first['id'], every['id']]
        occurrence = every['targetMs'] + 180000
        assert start['source']['occurrences'][1]['scheduledAtMs']==occurrence
        assert receipt('cold', every)==[(1, occurrence, start['sequence'], 2)]
        assert receipt('cold', first)==[(2, first['targetMs'], start['sequence'], 2)]
        assert record('cold', every)['targetMs']==every['targetMs']+240000
        assert record('cold', first)['state']=='exhausted'
        assert tick(sdk, db, 'cold', cfg, when)['error']=='schedule_not_due'
        assert peer.calls==2
        print('PASS cold original session coalesces sources and retains authorization boundaries')

        peer.proposal=None
        sdk.lib.dc_close(db)
        db=None
        died=subprocess.run([sys.executable,'-B',str(Path(__file__).resolve()), sdk_path,
                             '--crash',str(state),json.dumps(cfg),str(lost['targetMs'])],
                            timeout=25)
        assert died.returncode==73 and peer.calls==2
        db=sdk.lib.dc_open(os.fsencode(state))
        assert db
        assert receipt('crash',lost)==[(1,lost['targetMs'],0,5)]
        assert messages('crash')[0]['source']['occurrences'][0]['id']==lost['id']
        assert tick(sdk, db, 'crash', cfg, lost['targetMs'])['error']=='schedule_chat_unavailable_or_busy'
        result=sdk.take(sdk.lib.dc_run_with_secret(db,b'crash',wire(cfg),None,None,b''))
        assert result['error']=='schedule_recovery_required' and peer.calls==2
        inspect=sdk.get(db,'recovery.inspect',chat='crash')
        sdk.get(db,'recovery.abandon',chat='crash',stateHash=inspect['stateHash'])
        assert tick(sdk, db, 'crash', cfg, lost['targetMs'])['error']=='schedule_not_due'
        result=tick(sdk, db, 'crash', cfg, lost['targetMs']+60000)
        assert result['status']=='completed' and peer.calls==3,result
        assert len(receipt('crash',lost))==2
        print('PASS real source commit survives process loss; only the next occurrence runs')

        approvals=[]

        @APPROVE
        def refuse(_, name, args):
            approvals.append((name, json.loads(args)['path']))
            return 0

        peer.proposal=('write_file',dict(path='denied.txt', text='Owned content', expected_sha256='new'))
        outcome=tick(sdk,db,'effect',cfg,effect['targetMs'],Hooks(None,EVENT(),refuse,CANCEL()))
        assert outcome['status']=='denied',outcome
        assert approvals==[(b'write_file','denied.txt')] and not (work/'effect'/'denied.txt').exists()
        assert receipt('effect',effect)==[(1,effect['targetMs'],0,3)]
        print('PASS scheduled writes require an actual effect approval even in the chat full-access mode')

        peer.proposal = None
        calls_before_retime = peer.calls
        unaffected = create('retimed', 'Unaffected reminder', kind='after', seconds=1)
        interval = create('retimed', 'Retimed UTC reminder', kind='every', seconds=60)
        calendar = create('retimed', 'Retimed local reminder', kind='every', seconds=60)
        legacy = create('legacy-retimed', 'Legacy retimed reminder', kind='every', seconds=60)
        still_periodic = create('legacy-retimed', 'Unchanged interval', kind='every', seconds=300)

        def retime(chat, row, **timing):
            return sdk.get(db, 'schedule.update', chat=chat, id=row['id'],
                           revision=row['revision'], targetMs=row['targetMs'], timing=timing)

        instant = (max(interval['targetMs'], calendar['targetMs'], legacy['targetMs']) // 1000 + 5) * 1000
        local = datetime.fromtimestamp((instant + 1000) // 1000, timezone.utc)
        utc_once = retime('retimed', interval, kind='at', utcMs=instant)
        local_once = retime('retimed', calendar, kind='at', date=local.strftime('%Y-%m-%d'),
                            time=local.strftime('%H:%M:%S'), timeZone='UTC')
        legacy_once = retime('legacy-retimed', legacy, kind='at', utcMs=instant)
        assert utc_once['targetMs'] == legacy_once['targetMs'] == instant
        assert local_once['targetMs'] == instant + 1000
        assert instant + 1000 < still_periodic['targetMs']
        sdk.lib.dc_close(db)
        db = None
        sql = isolated_sqlite.connect(state/'conversations.sqlite')
        try:
            flags = dict(sql.execute("SELECT id,recurring FROM session_schedules WHERE identity='local'"
                                     " AND session='retimed'").fetchall())
            sql.execute("UPDATE session_schedules SET recurring=1 WHERE identity='local' AND session=? AND id=?",
                        ('legacy-retimed', legacy_once['id']))
            sql.commit()
        finally:
            sql.close()
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db

        for chat, rows in (('retimed', (unaffected, utc_once, local_once)),
                           ('legacy-retimed', (legacy_once,))):
            for row in rows:
                saved = record(chat, row)
                for field in ('revision', 'targetMs', 'timing', 'title', 'prompt'):
                    assert saved[field] == row[field], saved
            result = tick(sdk, db, chat, cfg, instant + 1000)
            assert result.get('status') == 'completed', (chat, result)
            start = messages(chat)[0]
            assert [(item['id'], item['scheduledAtMs']) for item in start['source']['occurrences']] == [
                (row['id'], row['targetMs']) for row in rows]
            for row in rows:
                assert receipt(chat, row) == [(row['revision'], row['targetMs'], start['sequence'], 2)]
                assert record(chat, row)['state'] == 'exhausted'
            assert tick(sdk, db, chat, cfg, instant + 62000)['error'] == 'schedule_not_due'
            print('PASS {} reminder batch delivers once after reopening'.format(chat))
        assert peer.calls == calls_before_retime + 2
        assert flags == {row['id']: 0 for row in (unaffected, utc_once, local_once)}, flags
        assert tick(sdk, db, 'legacy-retimed', cfg, still_periodic['targetMs'])['status'] == 'completed'
        assert record('legacy-retimed', still_periodic)['targetMs'] == still_periodic['targetMs'] + 300000
    finally:
        if db:
            sdk.lib.dc_close(db)


if __name__=='__main__':
    path=str(Path(sys.argv[1]).resolve())
    if len(sys.argv)>2:
        assert sys.argv[2]=='--crash'
        crash(path,Path(sys.argv[3]),json.loads(sys.argv[4]),int(sys.argv[5]))
    else:
        sdk=SDK(path)
        sdk.lib.dc_run_with_secret.argtypes=[P,S,S,S,P,S]
        sdk.lib.dc_run_with_secret.restype=P
        with tempfile.TemporaryDirectory(prefix='dunlin-schedule-') as root, ModelServer(('127.0.0.1',0),SchedulePeer) as peer:
            peer.calls=0
            peer.proposal=peer.result=None
            worker=threading.Thread(target=peer.serve_forever,daemon=True)
            worker.start()
            try:
                exercise(sdk,path,Path(root),peer)
            finally:
                peer.shutdown()
                worker.join()
