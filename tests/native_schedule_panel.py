"""Exercise the real macOS schedule button, sheet and controls in private chats."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from desktop_skill_draft_management import SDK


def exercise(executable, actions, sdk, scratch):
    with tempfile.TemporaryDirectory(prefix='schedule-panel-owned-', dir=scratch) as directory:
        root = Path(directory)
        data, work = root/'data', root/'work'
        data.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(data))
        assert db
        try:
            for chat in ('visible', 'other'):
                assert sdk.lib.dc_add_chat(db, chat.encode(), chat.encode(), os.fsencode(work))
            sdk.get(db, 'schedule.create', chat='other', title='Other reminder',
                    prompt='Owned other prompt', timing=dict(kind='after', seconds=3600))
        finally:
            sdk.lib.dc_close(db)

        subprocess.run([executable, '--data-dir', str(data)], check=True, timeout=120,
                       env=dict(os.environ, DUNLIN_TEST_SCHEDULE_AX=actions))
        db = sdk.lib.dc_open(os.fsencode(data))
        assert db
        try:
            rows = sdk.get(db, 'schedule.list', chat='visible')
            assert {row['timing']['kind'] for row in rows} == {'at', 'every', 'daily', 'weekly', 'cron'}
            assert [row['title'] for row in sdk.get(db, 'schedule.list', chat='other')] == ['Other reminder']
        finally:
            sdk.lib.dc_close(db)
        print('PASS persisted schedule state remains scoped to its original chat.')


if __name__ == '__main__':
    executable, actions, sdk_path, scratch = sys.argv[1:]
    exercise(executable, os.path.abspath(actions), SDK(sdk_path), scratch)
