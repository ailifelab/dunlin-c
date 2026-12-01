"""GTK query controls, loopback inference and identity fencing in native fixtures."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from desktop_catalog_native_fixture import GtkCatalogControls
from desktop_local_embedding import answer, declare, fake_key, model, P, S, server
from gtk_local_index_host import seed, take, wait_for


def prepare(db, port, requires_bearer):
    store = declare('dc_open', [S], P)(os.fsencode(db.parent))
    assert store
    vector = declare('dc_knowledge_vector_call', [P, S], P)
    knowledge = declare('dc_knowledge_call', [P, S], P)

    def call(method, op, **values):
        return take(method(store, json.dumps(dict(op=op, **values)).encode()))

    try:
        for i in range(16, 22):
            call(knowledge, 'knowledge.add', id=f'doc-{i}', name=f'Index fixture {i}',
                 text=f'lexicalprobe source {i}', scope='global', scopeID='')
        call(knowledge, 'knowledge.add', id='meaning', name='Harbour semantic match',
             text='港口讯号 · a harbour lamp warns ships', scope='global', scopeID='')
        call(vector, 'local.configure', enabled=True, wireModel=model.decode(), version='fixture@1',
             port=port, ipv6=False, dimensions=2, requiresBearer=requires_bearer)
        status = call(knowledge, 'knowledge.index.status')
        while status['scanAfter'] < status['scanUntil']:
            status = call(knowledge, 'knowledge.index.seed', limit=64)
        while True:
            job = call(vector, 'next')
            if not job:
                break
            coefficients = [0.5, -1.25] if job['node'] == 'meaning:chunk:0' else [0, 1]
            call(vector, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficients)
    finally:
        declare('dc_close', [P], None)(store)


def run(app, state, db, require_vault):
    env = dict(os.environ, GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    with server() as listener, (state.parent/'app.log').open('w+') as log:
        prepare(db, listener.server_port, require_vault)
        process = subprocess.Popen([str(app), '--data-dir', str(state)], env=env, stdout=log, stderr=log)
        controls = GtkCatalogControls(process)
        atspi = controls.atspi
        results = '检索结果'

        def settings_node(role, label):
            def within_settings(node):
                parent = node.get_parent()
                while parent:
                    if parent.get_name().endswith('设置'):
                        return True
                    parent = parent.get_parent()
                return False
            return next((node for node in controls.visible() if node.get_role() == role
                         and node.get_name() == label and within_settings(node)), None)

        def library():
            controls.click('设置…')
            controls.click('记忆与知识库')
            if not settings_node(atspi.Role.PUSH_BUTTON, '添加资料'):
                combo = settings_node(atspi.Role.COMBO_BOX, '人物记忆')
                assert combo and combo.do_action(0)
                controls.click('知识库')
            controls.find('添加资料')

        def search():
            wait_for(lambda: settings_node(atspi.Role.TEXT, 'Search'))
            entry = settings_node(atspi.Role.TEXT, 'Search')
            assert entry.get_editable_text_iface().set_text_contents('lexicalprobe')
            assert settings_node(atspi.Role.PUSH_BUTTON, '搜索').do_action(0)
            controls.find(results)

        def no_result_window():
            return not any(n.get_role() == atspi.Role.DIALOG and n.get_name() == results
                           for n in controls.visible())

        def read_detail():
            for node in controls.visible():
                if node.get_role() != atspi.Role.TEXT:
                    continue
                parent = node.get_parent()
                while parent:
                    if parent.get_name() == '资料来源':
                        return atspi.Text.get_text(node, 0, -1)
                    parent = parent.get_parent()
            return ''

        def select_other_identity(deadline):
            controls.click('身份与家庭')
            controls.click('切换…')
            picker = controls.find('本机身份',action=True,dialog='身份与家庭')
            assert picker.get_role() == atspi.Role.COMBO_BOX and picker.do_action(0)
            options = [n for n in controls.visible()
                       if n.get_role() == atspi.Role.MENU_ITEM and n.get_name() == 'Other Index Identity']
            assert options and options[-1].do_action(0)
            controls.click('切换',dialog='身份与家庭')

            def selected():
                with sqlite3.connect((state/'identities.sqlite').as_uri()+'?mode=ro', uri=True) as catalog:
                    return catalog.execute('SELECT selected FROM identity_state').fetchone()[0] == 'fixture-other'
            wait_for(selected, seconds=max(0,deadline-time.monotonic()))
            assert time.monotonic() < deadline, 'identity switch waited for the held response'
            wait_for(no_result_window)

        try:
            library()
            if require_vault:
                search()
                controls.find('Index fixture 21',dialog=results)
                controls.click('关闭',dialog=results)
                wait_for(no_result_window)
                assert not listener.observed
                controls.click('本地语义索引…')
                title = '本地语义索引'
                token = controls.find('本地服务令牌（可选）',dialog=title)
                assert token.get_editable_text_iface().set_text_contents(fake_key.decode())
                controls.click('保存令牌',dialog=title)

            search()
            controls.find('关键词与语义结果 · 部分覆盖',dialog=results)
            semantic = controls.find('Harbour semantic match',dialog=results)
            row = semantic.get_parent().get_parent()
            source = next(n for n in controls.walk(row) if n.get_name() == '查看来源')
            assert source.do_action(0)
            wait_for(read_detail)
            assert '港口讯号 · a harbour lamp warns ships' in read_detail()
            assert 'UTF-8 字节' in read_detail()
            controls.click('关闭',dialog='资料来源')
            controls.click('仅看关键词结果',dialog=results)
            controls.find('Index fixture 21',dialog=results)
            controls.click('下一页',dialog=results)
            controls.find('Index fixture 0',dialog=results)
            controls.click('关闭',dialog=results)
            wait_for(no_result_window)

            answer(listener,status=503)
            search()
            controls.find('Index fixture 21',dialog=results)
            controls.click('关闭',dialog=results)
            wait_for(no_result_window)

            answer(listener,delay=10)
            search()
            assert listener.cancel_event.wait(timeout=5)
            controls.find('正在检索…',dialog=results)
            controls.click('关闭',dialog=results)
            wait_for(no_result_window)

            listener.cancel_event.clear()
            search()
            assert listener.cancel_event.wait(timeout=5)
            release_at = time.monotonic()+10
            select_other_identity(release_at-1)
            library()
            search()
            controls.find('这页没有匹配的资料。',dialog=results)
            time.sleep(max(0,release_at+0.25-time.monotonic()))
            controls.find('这页没有匹配的资料。',dialog=results)
            expected = ('Bearer '+fake_key.decode()) if require_vault else None
            assert listener.observed == [
                ('/v1/embeddings',expected,dict(model=model.decode(),input='lexicalprobe',encoding_format='float'))
            ] * 4
            print('PASS GTK fusion and original source, keyword paging, HTTP fallback, close and identity cancellation')
        except BaseException:
            print([(node.get_role_name(),node.get_name()) for node in controls.visible()],flush=True)
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
            log.seek(0)
            print(log.read()[-3500:],end='')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='owned-gtk-query-') as directory:
        state = Path(directory)/'state'
        run(Path(sys.argv[2]),state,seed(state),sys.argv[3]=='vault')
