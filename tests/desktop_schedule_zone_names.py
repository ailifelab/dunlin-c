"""Check the actual Desktop zone admission and a standalone C11 name resolver."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_goal_tools import Peer
from desktop_plan_review import ModelServer
from desktop_skill_draft_management import SDK, wire


def standalone(library, reference):
    resolve = C.CDLL(library).dl_schedule_zone_canonical
    resolve.argtypes = [C.c_char_p]
    resolve.restype = C.c_char_p
    expected = [json.loads(line) for line in Path(reference).read_text().splitlines()]
    assert len(expected) > 1000
    for row in expected:
        actual = resolve(row['name'].encode())
        assert (actual.decode() if actual else None) == row['canonical'], (row, actual)
    assert resolve(None) is None
    print('PASS {} fixed DSH name observations in an independent C11 host'.format(len(expected)))


def desktop(library):
    sdk = SDK(library)
    with tempfile.TemporaryDirectory(prefix='dunlin-zone-names-') as folder,          ModelServer(('127.0.0.1', 0), Peer) as peer:
        server = threading.Thread(target=peer.serve_forever, daemon=True)
        server.start()
        root = Path(folder)
        store, work = root/'state', root/'work'
        store.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(store))
        assert db

        def daily(name):
            return dict(kind='daily', time='08:00:00', timeZone=name)

        def create(name):
            return sdk.request(db, 'schedule.create', chat='root', title='Owned name',
                               prompt='Owned prompt', timing=daily(name))

        def model(action, args):
            peer.proposal = ('schedule_'+action, args)
            peer.result = None
            settings = dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                            model='owned', protocol='chat', stream=False, desktop_tools='ask')
            turn = sdk.take(sdk.lib.dc_run(db, b'model', wire(settings), b'Owned tool turn', None))
            assert turn['status'] == 'completed' and peer.result is not None, turn
            return peer.result

        try:
            for chat in ('root', 'model'):
                assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
            original = create('us/eastern')
            assert original['ok'] and original['data']['timing']['timeZone'] == 'America/New_York', original
            row = original['data']
            exact = dict(id=row['id'], revision=row['revision'], targetMs=row['targetMs'])
            no_op = sdk.get(db, 'schedule.update', chat='root', **exact, timing=daily('us/eastern'))
            assert no_op == row, (no_op, row)

            utc = create('ETC/UTC')
            assert utc['ok'] and utc['data']['timing']['timeZone'] == 'UTC', utc
            moved = sdk.get(db, 'schedule.update', chat='root', **exact, timing=daily('Etc/UTC'))
            assert moved['id'] == row['id'] and moved['revision'] == row['revision']+1
            assert moved['timing']['timeZone'] == 'UTC' and moved['targetMs'] != row['targetMs']
            assert sdk.request(db, 'schedule.update', chat='root', **exact, timing=daily('Etc/UTC'))['error'] == 'schedule_stale'

            # Seed the exact on-disk shape of a schedule from an older SDK.
            from desktop_fixture_sqlite import isolated_sqlite
            sql = isolated_sqlite.connect(store/'conversations.sqlite')
            try:
                sql.execute('UPDATE session_schedules SET rule=? WHERE id=?',
                            (wire(daily('US/Eastern')).decode(), moved['id']))
                sql.commit()
            finally:
                sql.close()
            legacy = sdk.get(db, 'schedule.get', chat='root', id=moved['id'])
            sdk.lib.dc_close(db)
            db = sdk.lib.dc_open(os.fsencode(store))
            assert db
            edited = sdk.get(db, 'schedule.update', chat='root', id=legacy['id'], revision=legacy['revision'],
                             targetMs=legacy['targetMs'], title='Legacy text only', timing=daily('US/Eastern'))
            assert edited['timing'] == legacy['timing'] and edited['targetMs'] == legacy['targetMs'], edited
            no_timing = sdk.get(db, 'schedule.update', chat='root', id=edited['id'], revision=edited['revision'],
                                targetMs=edited['targetMs'], prompt='No timing supplied')
            assert no_timing['timing'] == legacy['timing'] and no_timing['targetMs'] == legacy['targetMs']

            for name in ('utc', 'Etc/UTC ', 'America/../UTC', 'right/Etc/UTC', 'No/Such_Zone'):
                assert create(name)['error'] == 'schedule_invalid_timing', name
            monthly = dict(title='Owned calendar model', prompt='Owned model reminder')
            active = model('create', dict(monthly, daily=dict(time='13:00:00', time_zone='us/eastern')))
            assert active['timeZone'] == 'America/New_York', active
            again = model('update', dict(id=active['id'], daily=dict(time='13:00:00', time_zone='US/EASTERN')))
            assert again['id'] == active['id'] and again['timeZone'] == active['timeZone'], again
            record = sdk.get(db, 'schedule.get', chat='model', id=active['id'])
            assert record['revision'] == 1, record
            rejected = model('create', dict(monthly, daily=dict(time='13:00:00', time_zone='Etc/UTC ')))
            assert rejected['code'] == 'invalid_time_zone', rejected
            assert len(sdk.get(db, 'schedule.list', chat='model')) == 1
            missing = 'SystemV/EST5EDT'
            if not (Path('/usr/share/zoneinfo')/missing).is_file():
                rejected = model('create', dict(monthly, daily=dict(time='13:00:00', time_zone=missing)))
                assert rejected['code'] == 'invalid_time_zone', rejected
            print('PASS workspace and model canonicalize aliases before storing and preserve precise legacy and no-op edits')
        finally:
            if db:
                sdk.lib.dc_close(db)
            peer.shutdown()
            server.join()


if __name__ == '__main__':
    if sys.argv[1] == '--standalone':
        standalone(*sys.argv[2:])
    else:
        desktop(sys.argv[1])
