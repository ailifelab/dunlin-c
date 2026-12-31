"""只改验收副本的旧指纹。真实 Node 候选必须经复核才能替换失效授权。"""
import ctypes as C
import json
import os
from pathlib import Path
import shutil
import sqlite3
import sys
import tempfile
from contextlib import closing

from desktop_compatibility_engine import SDK, Fixture, P, S, Hooks

assert sys.platform == 'darwin' and __debug__
sdk = SDK(sys.argv[1])
sdk.lib.dc_extensions_call.argtypes = [P, S, C.POINTER(Hooks)]
sdk.lib.dc_extensions_call.restype = P
node = Path(shutil.which('node')).resolve(strict=True)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve()
    state = root / 'state'
    state.mkdir(mode=0o700)
    f = Fixture(sdk, root, state, Path(sys.argv[2]).resolve(), node)
    try:
        initial = f.good('compat.enable', node=str(node))
        assert initial['healthy']
        repair = dict(node=str(node), repair=True)
        f.bad('compat.plan', 'compatibility_repair_state_changed', **repair)
        f.close()
        def query(sql, *args):
            with closing(sqlite3.connect(state / 'conversations.sqlite')) as db:
                rows = db.execute(sql, args).fetchall()
                db.commit()
                return rows
        def stored():
            return json.loads(query('SELECT identity FROM compatibility_engine_identity')[0][0])
        def replace(identity):
            query('UPDATE compatibility_engine_identity SET identity=?', json.dumps(identity))
        saved = stored()
        stale = dict(saved, assetSha256='a' * 64)
        replace(stale)
        f.open()
        assert not f.status()['healthy']
        f.bad('compat.enable', 'compatibility_saved_identity_changed', node=str(node))
        f.bad('compat.plan', 'compatibility_invalid_repair', rollback=1, **repair)
        f.bad('compat.plan', 'compatibility_invalid_repair', assetDigest='a'*64, **repair)
        f.bad('compat.plan', 'compatibility_invalid_repair', repair='true', node=str(node))
        plan = f.good('compat.plan', **repair)
        assert plan['current'] == stale and plan['target'] == saved and plan['repair'] is True
        f.bad('compat.switch', 'compatibility_switch_review_required', **repair)
        f.bad('compat.switch', 'compatibility_switch_plan_changed', review='0'*64, **repair)
        assert not f.status()['healthy'] and stored() == stale
        print('PASS no implicit recovery, no active replacement, invalid, mixed and unconfirmed selections rejected')
        changed = dict(stale, sha256='b'*64)
        replace(changed)
        f.bad('compat.switch', 'compatibility_switch_plan_changed', review=plan['review'], **repair)
        assert stored() == changed and not f.status()['healthy']
        assert not f.good('compat.transitions')
        print('PASS stale repair declined with no transition')
        # 原版插件的非迁移文件只核摘要。额外内容、链接、宽权限和过期预览均不能通过。
        profile = state / 'Compatibility/dsh/.dsh'
        market = profile / 'profiles/web/.dsh-market'
        hub = profile / 'dsh-project-manager/hub'
        for leaf in (market, hub / 'repos', hub / 'groups'):
            leaf.mkdir(parents=True, mode=0o700, exist_ok=True)
            for p in [leaf, *leaf.parents]:
                if p == profile.parent:break
                p.chmod(0o700)
        files = [market/'state.json',market/'log.ndjson',hub/'AGENTS.md']
        for file in files:
            file.write_text('PRIVATE_RETAINED')
            file.chmod(0o600)
        notice = f.good('compat.plan', **repair)
        assert len(notice['workerProfile']['retainedFiles']) == 3
        assert 'PRIVATE_RETAINED' not in json.dumps(notice)
        for extra in [profile/'unknown',market/'unlisted',hub/'repos/local']:
            extra.touch()
            f.bad('compat.plan','compatibility_profile_unsupported',**repair)
            extra.unlink()
        last=files[-1]
        last.chmod(0o644)
        f.bad('compat.plan','compatibility_profile_unsupported',**repair)
        last.unlink()
        last.symlink_to(files[0])
        f.bad('compat.plan','compatibility_profile_unsupported',**repair)
        last.unlink()
        os.link(files[0],last)
        f.bad('compat.plan','compatibility_profile_unsupported',**repair)
        last.unlink()
        last.write_text('PRIVATE_CHANGED')
        last.chmod(0o600)
        f.bad('compat.switch','compatibility_switch_plan_changed',review=notice['review'],**repair)
        expected = {p:p.read_bytes() for p in files}
        same = f.good('compat.plan', **repair)
        result = f.good('compat.switch', review=same['review'], **repair)
        assert result['healthy'] and result['generation'] == initial['generation'] + 1
        assert stored() == saved
        selected = state / 'Compatibility/profiles/1/.dsh'
        assert selected.is_dir()
        for p,content in expected.items():
            assert p.read_bytes() == content
            assert not (selected/p.relative_to(profile)).exists()
        print('PASS known original plugin files retained only, unknown, modified and linked inputs refused')
        receipts = f.good('compat.transitions')
        assert len(receipts) == 1 and receipts[0]['state'] == 'published'
        assert receipts[0]['oldStopped'] and receipts[0]['plan']['review'] == same['review']
        f.bad('compat.switch', 'compatibility_repair_state_changed', review=same['review'], **repair)
        print('PASS one reviewed switch, matching receipt and no replay')
        f.close()
        f.open()
        assert f.good('compat.enable', node=str(node), resumeOnly=True)['healthy']
        f.initial = result
        f.install(root)
        f.call_plugin('after-repair')
        print('PASS restart restores same Node identity and real tool receipt')
    finally:
        f.close()
