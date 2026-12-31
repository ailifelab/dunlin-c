"""独立验证后台 Workflow 在发布前强退后的恢复，不依赖前台 guest 成功启动。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from desktop_skill_draft_management import SDK

if not __debug__ or sys.platform != 'darwin':
    raise SystemExit('需要 macOS 且必须启用断言')

folder, assets, node = map(Path, sys.argv[1:])
tests = Path(__file__).resolve().parent
sdk = SDK(folder / 'peer.dylib')
assert hasattr(sdk.lib, 'set_swarm_peer_v3')
anchor = 'background-unpublished'
with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as directory:
    state, work = Path(directory)/'state', Path(directory)/'project'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        provider = dict(id='local', name='local', routeID='local-router',
                        endpoint='http://127.0.0.1:18765/local/v1', protocolName='chat',
                        authentication='none', credentialID='credential-local')
        model = dict({k: provider[k] for k in ('endpoint', 'protocolName', 'authentication', 'credentialID')},
                     id='local', name='local', providerID='local', model='workflow-fixture', maxOutput=256)
        revision = sdk.get(db, 'config.save', revision=0, providers=[provider], models=[model])['revision']
        sdk.get(db, 'projects.create', id='owned', name='Owned', path=str(work),
                instructions='', model='local', policy='ask', context=[])
        sdk.get(db, 'agents.create', id=anchor, project='owned', model='local',
                task=anchor, revision=revision)
        assert not [j for j in sdk.get(db, 'agents.list') if j.get('parent') == anchor]
    finally:
        sdk.lib.dc_close(db)

    # 沿用原测试的离线请求核对、审批回调和 tool.post_execute 强退点。
    result = subprocess.run([sys.executable, '-B', tests/'swarm_fixture.py', folder,
                             tests/'desktop_workflow_agents.py', assets, node,
                             '--crash-submit', state, anchor], timeout=20)
    assert result.returncode == 92, result.returncode
    for attempt in (1, 2):
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        try:
            child, = [j for j in sdk.get(db, 'agents.list') if j.get('parent') == anchor]
            assert child['state'] == 'cancelled', child
            if attempt == 1:
                identity = child['id']
            assert identity == child['id']
            sdk.get(db, 'extensions.assets', path=str(assets.resolve()))
            assert sdk.get(db, 'compat.enable', node=str(node.resolve()))['state'] == 'ready'
            for op in ('agents.dispatchPending', 'agents.nativePending'):
                assert not [j for j in sdk.get(db, op) if j['id'] == identity or
                            j.get('parent') == anchor or j.get('chat') == 'agent-'+anchor], op
            assert not list(work.iterdir())
            print('PASS exit=92 reopen=%d cancelled, no dispatch/native pending or project write' % attempt)
        finally:
            sdk.lib.dc_close(db)
