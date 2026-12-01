"""Drive the production GTK knowledge controls with an isolated embedding service."""

import ctypes as C
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from desktop_catalog_native_fixture import GtkCatalogControls
from desktop_local_embedding import answer, declare, fake_key, I, model, P, S, server


def take(value):
    assert value
    try:
        result = json.loads(C.string_at(value))
        assert result['ok'], result
        return result.get('data')
    finally:
        declare('dc_free', [P], None)(value)


def seed(root):
    root.mkdir(mode=0o700)
    catalog = declare('dc_identity_open', [S], P)(os.fsencode(root))
    assert catalog
    request = declare('dc_identity_request', [P, S], P)
    try:
        take(request(catalog, b'{"op":"create","id":"fixture-other","name":"Other Index Identity","kind":"person","members":[]}'))
        identity, = (row for row in take(request(catalog, b'{"op":"list"}')) if row['selected'])
    finally:
        declare('dc_identity_close', [P], None)(catalog)
    directory = Path(identity['directory'])
    store = declare('dc_open', [S], P)(os.fsencode(directory))
    assert store and declare('dc_bind_identity', [P, S], I)(store, identity['id'].encode())
    request = declare('dc_knowledge_call', [P, S], P)
    try:
        for i in range(16):
            wire = dict(op='knowledge.add', id='doc-'+str(i), name='Index fixture '+str(i),
                        text='lexicalprobe source '+str(i), scope='global', scopeID='')
            take(request(store, json.dumps(wire).encode()))
    finally:
        declare('dc_close', [P], None)(store)
    return directory/'conversations.sqlite'


def wait_for(predicate, seconds=14):
    end = time.monotonic()+seconds
    while not predicate():
        assert time.monotonic() < end
        time.sleep(.1)


def run(app, data, db, require_vault):
    env = dict(os.environ, GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    label = '本地语义索引'
    settings = '使用钥匙环中的服务令牌'
    with server() as listener, server() as alternate, (data.parent/'app.log').open('wb') as log:
        app_process = subprocess.Popen([str(app),'--data-dir',str(data)], env=env,stdout=log,stderr=log)
        controls = GtkCatalogControls(app_process)
        atspi = controls.atspi

        def open_knowledge():
            controls.click('设置…')
            controls.click('记忆与知识库')
            if not any(n.get_name()=='本地语义索引…' for n in controls.visible()):
                roles = ('人物记忆','知识库')
                combo = next(n for n in controls.visible()
                             if n.get_role()==atspi.Role.COMBO_BOX and n.get_name() in roles)
                assert combo.do_action(0)
                controls.click('知识库')
            controls.click('本地语义索引…')
            controls.find('模型名',dialog=label)

        def reopen():
            controls.click('本地语义索引…')
            controls.find('模型名',dialog=label)

        def text(field,value):
            item = controls.find(field,dialog=label)
            assert item.get_editable_text_iface().set_text_contents(str(value))

        def sql(statement):
            with sqlite3.connect(db.as_uri()+'?mode=ro',uri=True) as connection:
                return connection.execute(statement).fetchone()[0]

        try:
            open_knowledge()
            controls.find('已关闭',dialog=label)
            assert not listener.observed
            for field,value in [('模型名',model.decode()),('模型版本','fixture@1'),
                                ('端口',listener.server_port),('向量维数',2)]:
                text(field,value)
            if require_vault:
                controls.click(settings,dialog=label)
            controls.click('启用索引',dialog=label)
            wait_for(lambda: sql("SELECT count(*) FROM knowledge_meta WHERE key='local_embedding'")==1)
            if require_vault:
                time.sleep(4)
                assert not listener.observed
                reopen()
                controls.find('本地服务令牌不可用或已被拒绝。',dialog=label)
                text('本地服务令牌（可选）',fake_key.decode())
                controls.click('保存令牌',dialog=label)

            wait_for(lambda: len(listener.observed) >= 1)
            assert listener.observed[0][1] == ('Bearer '+fake_key.decode() if require_vault else None)
            wait_for(lambda: sql('SELECT count(*) FROM knowledge_vectors')>=1)
            reopen()
            controls.click('暂停',dialog=label)
            wait_for(lambda: sql('SELECT paused FROM knowledge_index_control')==1)
            before = len(listener.observed)
            time.sleep(3.4)
            assert len(listener.observed)==before
            reopen()
            controls.find('已暂停',dialog=label)
            controls.click('恢复',dialog=label)
            wait_for(lambda: len(listener.observed)>before)
            if require_vault:
                reopen()
                text('端口',alternate.server_port)
                controls.click('更新模型设置',dialog=label)
                wait_for(lambda: sql("SELECT json_extract(value,'$.port') FROM knowledge_meta WHERE key='local_embedding'")
                         == alternate.server_port)
                time.sleep(4)
                assert not alternate.observed
                reopen()
                text('端口',listener.server_port)
                answer(listener,delay=12)
                controls.click('更新模型设置',dialog=label)
                assert listener.cancel_event.wait(10)
                held_at = time.monotonic()
                before_vectors = sql('SELECT count(*) FROM knowledge_vectors')
                calls = len(listener.observed)
                assert listener.observed[-1][1]=='Bearer '+fake_key.decode()
                controls.click('身份与家庭')
                controls.click('切换…')
                choose = controls.find('本机身份',action=True,dialog='身份与家庭')
                assert choose.get_role()==atspi.Role.COMBO_BOX
                assert choose.do_action(0)
                options = [node for node in controls.visible()
                           if node.get_role()==atspi.Role.MENU_ITEM and node.get_name()=='Other Index Identity']
                assert options and options[-1].do_action(0)
                controls.click('切换',dialog='身份与家庭')

                def identity_changed():
                    with sqlite3.connect((data/'identities.sqlite').as_uri()+'?mode=ro',uri=True) as catalog:
                        return catalog.execute('SELECT selected FROM identity_state').fetchone()[0]=='fixture-other'

                wait_for(identity_changed, seconds=9)
                open_knowledge()
                controls.find('已关闭',dialog=label)
                time.sleep(max(0, held_at+12.5-time.monotonic()))
                assert len(listener.observed)==calls and not alternate.observed
                assert sql('SELECT count(*) FROM knowledge_vectors')==before_vectors
                assert fake_key.decode() not in sql("SELECT value FROM knowledge_meta WHERE key='local_embedding'")
                print('PASS GTK Secret Service and actual Bearer, fail-closed after rebind, switch while HTTP held',flush=True)
            else:
                reopen()
                controls.click('关闭索引',dialog=label)
                wait_for(lambda: sql("SELECT json_extract(value,'$.enabled') FROM knowledge_meta WHERE key='local_embedding'")==0)
                before = len(listener.observed)
                time.sleep(3.4)
                assert len(listener.observed)==before
                print('PASS GTK anonymous indexing without Secret Service, pause, resume and disabled silence',flush=True)
        except BaseException:
            print([(n.get_role_name(),n.get_name()) for n in controls.visible()],flush=True)
            raise
        finally:
            if app_process.poll() is None:
                app_process.terminate()
                try:
                    app_process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    app_process.kill()
                    app_process.wait(timeout=5)
            print((data.parent/'app.log').read_text(encoding='utf-8',errors='replace')[-4000:])


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='owned-gtk-index-') as directory:
        state = Path(directory)/'state'
        run(Path(sys.argv[2]),state,seed(state),sys.argv[3]=='vault')
