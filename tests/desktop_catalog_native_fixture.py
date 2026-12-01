"""Disposable native catalog clients with an owned identity and source."""
import json
import os
from pathlib import Path
import subprocess
import time


class GtkCatalogControls:
    def __init__(self, process):
        import gi
        gi.require_version('Atspi', '2.0')
        from gi.repository import Atspi, GLib
        Atspi.init()
        self.process, self.atspi, self.glib = process, Atspi, GLib

    def walk(self, node):
        yield node
        for index in range(node.get_child_count()):
            child = node.get_child_at_index(index)
            if child:
                yield from self.walk(child)

    def visible(self):
        desktop = self.atspi.get_desktop(0)
        for index in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(index)
            if app and app.get_process_id() == self.process.pid:
                return [node for node in self.walk(app)
                        if node.get_state_set().contains(self.atspi.StateType.SHOWING)]
        return []

    def find(self, label, action=False, dialog=None):
        expiry = time.monotonic() + 18
        while time.monotonic() < expiry:
            assert self.process.poll() is None, self.process.returncode
            try:
                nodes = self.visible()
                if dialog:
                    window = next((node for node in nodes if node.get_role() == self.atspi.Role.DIALOG
                                   and node.get_name() == dialog), None)
                    nodes = self.walk(window) if window else []
                for node in nodes:
                    if node.get_name() == label and (not action or node.get_n_actions()):
                        return node
            except self.glib.Error as error:
                if 'does not exist' not in str(error):
                    raise
            time.sleep(.08)
        raise AssertionError((label, [node.get_name() for node in self.visible()]))

    def click(self, label, dialog=None):
        assert self.find(label, action=True, dialog=dialog).do_action(0)

    def open_sources(self):
        self.click('设置…')
        self.click('商店与来源')


def native_catalog(sdk, take, folder, backend, executable, url, key, gtk_action, envelope=None, arguments=(), prepare=None):
    state, home = folder/'native-data', folder/'native-home'
    state.mkdir(mode=0o700)
    home.mkdir(mode=0o700)
    identities = sdk.dc_identity_open(os.fsencode(state))
    assert identities
    try:
        result = take(sdk.dc_identity_request(identities, b'{"op":"list"}'))
        assert result['ok'], result
        selected, = [row for row in result['data'] if row['selected']]
    finally:
        sdk.dc_identity_close(identities)
    store = sdk.dc_open(os.fsencode(selected['directory']))
    assert store
    try:
        def call(op, **fields):
            wire = json.dumps(dict(op=op, id='owned', **fields)).encode()
            reply = take(sdk.dc_catalog_call(store, wire, None))
            assert reply['ok'], reply

        call('catalog.add', url=url, publicKey=key, title='Owned native catalog')
        if envelope:
            call('catalog.verify', envelope=envelope)
        if prepare:
            prepare(store)
    finally:
        sdk.dc_close(store)
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(folder/'native-config'),
               XDG_CACHE_HOME=str(folder/'native-cache'), XDG_DATA_HOME=str(folder/'native-local'))
    if backend == 'gtk':
        env.update(GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    logfile = folder/'native.log'
    try:
        with logfile.open('wb') as log:
            command = [str(Path(executable).resolve()), '--data-dir', str(state), *arguments]
            process = subprocess.Popen(command, env=env, stdout=log, stderr=log)
            try:
                if backend == 'gtk':
                    gtk_action(GtkCatalogControls(process))
                else:
                    assert backend == 'macos' and process.wait(timeout=65) == 0
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
    finally:
        print(logfile.read_text(encoding='utf-8', errors='replace')[-5000:])
