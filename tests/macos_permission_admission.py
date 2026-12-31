"""在前台准入和工作连接实际执行之间更改身份默认值，核对原回合、后来会话和显式覆盖。"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
from threading import Thread

from desktop_live_permissions import (lib, bind, P, S, Hooks, Model, EventHook, CancelHook,
                                      ApproveHook, request, execute, scripts, write)

old = sys.argv[2:] == ['--before']
if not old:
    bind('dc_live_permissions_open_for_chat', [S, S], P)


def select(root, mode):
    target = root / "settings.json"
    temp = root / "settings.next"
    temp.write_text(json.dumps(dict(general=dict(defaultPermissionMode=mode))))
    temp.replace(target)


def exercise(root, cfg):
    state = root / 'state'
    state.mkdir(mode=0o700)
    owner = lib.dc_open(os.fsencode(state))
    assert owner
    results = []

    def run(chat, first, later, override=None):
        identifier = chat.encode()
        work = root / chat
        work.mkdir()
        assert lib.dc_add_chat(owner, identifier, identifier, os.fsencode(work))
        select(state, first)
        if override:
            assert request(owner, 'permissions.set', chat, mode=override)['ok']
        assert request(owner, 'permissions.get', chat)['data']['mode'] == (override or first)
        # 窗口已提交第一条消息。此时工作连接还没有取到知识检索结果，实时切换仍不可用。
        token = lib.dc_live_permissions_open() if old else lib.dc_live_permissions_open_for_chat(
            os.fsencode(state), identifier)
        assert token and not lib.dc_live_permissions_get(token)
        assert not lib.dc_live_permissions_set(token, later.encode())
        select(state, later)
        worker = lib.dc_open_chat_worker(owner, identifier)
        assert worker
        mode_events, approvals = [], []

        @EventHook
        def event(_, topic, info):
            if topic == b'permissions.live':
                mode_events.append(lib.dc_live_permissions_get(token))

        @CancelHook
        def cancelled(_):
            return 0

        @ApproveHook
        def review(_, tool, args):
            approvals.append(tool)
            return 0

        hooks = Hooks(None, event, review, cancelled)
        scripts[chat] = [write('fixed.txt')]
        try:
            reply = execute(worker, identifier, cfg, identifier, hooks, token)
            assert not lib.dc_live_permissions_get(token)
            assert not lib.dc_live_permissions_set(token, b'full-access')
            assert not lib.dc_run_message_with_live_permissions(
                worker, identifier, cfg, identifier, C.byref(hooks), b'', None, None, None, None, None, token)
        finally:
            lib.dc_live_permissions_close(token)
            lib.dc_close(worker)
        original = override or first
        actual = mode_events[0].decode() if mode_events and mode_events[0] else ''
        assert mode_events == [actual.encode(), None]
        assert actual in ('request', 'agent', 'full-access')
        asked = actual == 'request'
        assert approvals == ([b'write_file'] if asked else [])
        assert reply['status'] == ('denied' if asked else 'completed'), reply['status']
        if asked:
            assert not any(work.iterdir())
        else:
            assert [p.name for p in work.iterdir()] == ['fixed.txt']
            assert (work / 'fixed.txt').read_text() == 'owned:fixed.txt'
        assert request(owner, 'permissions.get', chat)['data']['mode'] == (override or later)
        print(chat, 'initial', original, 'next', later, 'live', actual, 'reviews', len(approvals),
              'writes', int(not asked), flush=True)
        results.append(original == actual)

    try:
        run('lower', 'full-access', 'request')
        run('assist', 'agent', 'request')
        run('raise', 'request', 'full-access')
        run('explicit', 'full-access', 'agent', 'request')
        run('pinned', 'request', 'request', 'agent')
        if not old:
            other = root / 'other'
            other.mkdir(mode=0o700)
            select(other, 'full-access')
            worker = lib.dc_open_chat_worker(owner, b'lower')
            assert worker
            try:
                for directory, chat in ((other, b'lower'), (state, b'raise')):
                    wrong = lib.dc_live_permissions_open_for_chat(os.fsencode(directory), chat)
                    assert wrong
                    try:
                        assert not lib.dc_run_message_with_live_permissions(worker, b'lower', cfg, b'wrong', None,
                            b'', None, None, None, None, None, wrong)
                    finally:
                        lib.dc_live_permissions_close(wrong)
            finally:
                lib.dc_close(worker)
        assert all(results), '运行前设置的下一回合权限提前改变了已发出消息的授权'
        print('PASS initial modes held, explicit override wins, controls isolated and single use')
    finally:
        lib.dc_close(owner)


with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as server:
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        config = json.dumps(dict(base_url='http://127.0.0.1:%d/v1' % server.server_port, model='fixture',
                                 protocol='chat', stream=False, desktop_tools='ask')).encode()
        with tempfile.TemporaryDirectory(prefix='dunlin-mode-') as base:
            exercise(Path(base).resolve(), config)
    finally:
        server.shutdown()
        thread.join()
