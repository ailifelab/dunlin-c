"""目标终态必须与该自动轮最终结算一致。仅使用临时库、回环模型和受控故障。"""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal import ref
from desktop_goal_round import RoundPeer, drive
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer
from desktop_skill_draft_management import SDK, wire


class SettlementPeer(RoundPeer):
    def do_POST(self):
        if self.server.calls == 1:
            self.server.probe()
            self.server.fail = self.server.break_final
        super().do_POST()


def exercise(sdk, root, peer):
    state, work = root/'state', root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    config = dict(base_url='http://127.0.0.1:{}/v1'.format(peer.server_port), model='owned',
                  protocol='chat', stream=False, desktop_tools='ask')
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    read = sdk.lib.dc_read_view
    read.argtypes, read.restype = [C.c_char_p, C.c_char_p], C.c_void_p

    def view(chat):
        return sdk.take(read(os.fsencode(state), wire(dict(op='goal.get', chat=chat))))['data']

    def get(chat):
        return sdk.get(db, 'goal.get', chat=chat)

    def history(chat):
        return sdk.get(db, 'goal.rounds', chat=chat)

    def start(chat, maximum=4):
        assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
        return sdk.get(db, 'goal.create', chat=chat, objective='Owned '+chat, maxGoalRounds=maximum)

    def attempt(chat, g, failure=False, cancel=False, revise=False):
        peer.calls = 0
        peer.fail = False
        peer.break_final = failure
        peer.proposal = ('update_goal', dict(action='complete', goal_id=g['id'], revision=g['revision']))
        peer.result = None
        probe = []
        peer.probe = lambda: probe.append(view(chat))
        events = []

        @EVENT
        def after(_, topic, payload):
            if topic == b'tool.post_execute':
                events.append(topic)
                if revise:
                    events.append(sdk.request(db, 'goal.edit', chat=chat, objective='Revised', **ref(g)))

        @CANCEL
        def stop(_):
            return int(cancel and bool(events))

        result = drive(sdk, db, chat, config, g, Hooks(None, after, APPROVE(), stop))
        live, final = get(chat), history(chat)[0]
        print(chat, result['status'], live['phase'], live['activation'], final['status'], final['reason'],
              'during', [row['phase'] for row in probe], flush=True)
        assert events and (failure or cancel or result['status'] in ('completed','unknown')), result
        if failure:
            assert result['status'] == 'failed' and final['status'] == 'failed'
            assert live['phase'] == 'active' and live['activation'] == 'disarmed', live
            assert live['revision'] == g['revision']
        elif cancel:
            assert result['status'] == 'cancelled' and final['status'] == 'cancelled'
            assert live['phase'] == 'paused' and live['activation'] == 'disarmed'
        elif revise:
            assert len(events) == 2 and events[1].get('ok'), events
            assert live['objective'] == 'Revised' and live['phase'] == 'active'
            assert final['reason'] == 'goal_changed' and live['activation'] == 'armed'
        elif chat == 'rollback':
            assert result['status'] == 'unknown' and final['status'] == 'running'
            assert live['phase'] == 'active'
        else:
            assert result['status'] == final['status'] == 'completed'
            assert live['phase'] == 'complete' and live['activation'] == 'disarmed'
            assert live['revision'] == g['revision'] + 1 and final['reason'] == 'goal_complete'
        if not cancel and not revise:
            assert len(probe) == 1 and probe[0]['phase'] == 'active' and probe[0]['completionPending']
            assert probe[0]['revision'] == g['revision']
        if not failure and not cancel:
            assert peer.result['goal']['completionPending'] and peer.result['goal']['phase'] == 'active'
        return live

    try:
        g = attempt('failure', start('failure'), failure=True)
        assert not view('failure').get('completionPending')
        attempt('cancel', start('cancel'), cancel=True)
        attempt('revised', start('revised'), revise=True)
        attempt('last', start('last', 1))
        res = sdk.get(db, 'goal.resume', chat='failure', **ref(g))
        attempt('failure', res)
        assert [r['status'] for r in history('failure')] == ['completed', 'failed']
        direct = start('manual')
        assert sdk.get(db, 'goal.complete', chat='manual', **ref(direct))['phase'] == 'complete'
        with isolated_sqlite.connect(state/'conversations.sqlite') as fixture:
            fixture.execute("CREATE TRIGGER stop_commit BEFORE UPDATE OF status ON chat_goal_rounds "
                            "WHEN NEW.chat='rollback' AND NEW.status='completed' BEGIN SELECT RAISE(ABORT,'owned');END")
        attempt('rollback', start('rollback'))
        sdk.lib.dc_close(db)
        db = None
        for _ in range(2):
            db = sdk.lib.dc_open(os.fsencode(state))
            assert db
            for name in ('failure','last','manual'):
                assert get(name)['phase'] == 'complete' and view(name)['phase'] == 'complete'
            row = get('rollback')
            assert row['phase'] == 'active' and row['activation'] == 'disarmed' and not row.get('completionPending')
            assert history('rollback')[0]['status'] == 'interrupted' and get('cancel')['phase'] == 'paused'
            sdk.lib.dc_close(db)
            db = None
        print('PASS failed final, cancellation, new revision, last round, host completion, rollback and two restarts')
    finally:
        if db:
            sdk.lib.dc_close(db)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='owned-settlement-') as path, ModelServer(('127.0.0.1',0), SettlementPeer) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            exercise(SDK(sys.argv[1]), Path(path), server)
        finally:
            server.shutdown()
            worker.join()
