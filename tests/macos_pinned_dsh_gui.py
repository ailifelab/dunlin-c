"""实际 Copilot 窗口中的六包原版测试，绑定与管理操作只限本轮新建的测试资料。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import sys
import time

from desktop_plugin_http import plugin_http
from macos_owned_gui import window
from macos_pinned_dsh_cli import cases, receipt_data
from macos_pinned_dsh_profile import call, owner, pins, prepare, sdk


SELECT = {
    'dsh-better-sidebar': '查看当前聊天的项目文件',
    'dsh-catppuccin': '查看 Catppuccin 主题与已保存的选择',
    'dsh-checkpoint-rewind': '/checkpoint',
    'dsh-image-gen': 'canvas_state',
    'dsh-project-manager': '查看项目看板的活跃卡片',
    'dshmarket': '列出插件市场的本地预设',
}
PAGES = {
    'dsh-better-sidebar': '任务管理',
    'dsh-image-gen': '导入图片',
    'dsh-checkpoint-rewind': '检查点时间线',
    'dsh-project-manager': '搜索卡片',
    'dshmarket': '插件由 Dunlin C 托管安装',
}


def populate(root, assets):
    # 数据通过原版 HTTP 服务写入，之后退出宿主，窗口读取的都是冷启动后的值。
    with owner(root / 'state') as db:
        call(db, 'extensions.assets', path=str(assets))
        assert call(db, 'extensions.restore')['restored'] == 6
        sessions = {r['package']: r['instance'] for r in call(db, 'extensions.clients')}
        rows = {r['package']: r for r in call(db, 'extensions.list')}
        assert set(sessions) == set(rows) == set(SELECT)

        def http(name, url, method, body):
            row = rows[name]

            def request(action, arguments):
                result = call(db, 'extensions.command', source=row['source'], package=name,
                              version=row['version'], instance=sessions[name], chat='owned',
                              command=action, arguments=arguments)
                assert result['ok'] and result['effectState'] == 'reported'
                return result['data']
            answer = plugin_http(request, url, method, body)['body']
            assert answer['ok'], (name, answer)
            return answer
        http('dsh-catppuccin', '/catppuccin/state', 'PUT', {'skin': 'catppuccin-mocha'})
        http('dshmarket', '/dsh-market/presets', 'POST', dict(action='save', name='Owned preset',
                                                              bundleOrder=[], disabled=[]))
        route = '/_dsh/dsh-project-manager/'
        group = http('dsh-project-manager', route + 'group/create', 'POST', {'name': 'Owned group'})
        http('dsh-project-manager', route + 'card/create', 'POST',
             dict(group=group['result']['id'], title='Owned card'))
        assert call(db, 'extensions.quiesce')['closed'] == 6


def actions(run, expect, root):
    def press(name):
        assert run('press', name) == '0', name

    def wait(regex, absent=(), seconds=40):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            view = run('dump', required=False)
            if view and re.search(regex, view) and not any(item in view for item in absent):
                return view
            time.sleep(.2)
        raise AssertionError((regex, absent))

    def activate():
        expect('chat.row.owned', 'DSH 六包验收', 'settings.open', limit=100)
        run('front')
        expect(*['plugin.page.' + name for name in PAGES], limit=100)
        press('chat.row.owned')
        press('settings.open')
        expect('com_apple_SwiftUI_Settings_window', 'DSH 兼容环境')
        press('插件')
        expect('已下载插件', *['plugin.enabled.' + name for name in SELECT], limit=40)
        for name in SELECT:
            wait('plugin.enabled.' + re.escape(name) + r' .* 1\s*\n')
        print('PASS settings show six enabled original packages')

    def invoke(name):
        action, params, marker = cases[name]
        title = SELECT[name]
        item = 'plugin.tools.' + name
        view = expect(item)
        if title not in view:
            press(item)
        expect(title)
        press(title)
        label = '命令：' + ('/checkpoint' if params else action)
        view = expect('AXSheet', '当前聊天：DSH 六包验收', label, 'AXTextArea')
        if params:
            line, = [r for r in view.splitlines() if 'AXTextArea' in r and '命令参数' in r]
            field = '#' + line.split()[0]
            assert run('focus', field) == '0'
            time.sleep(.15)
            line, = [r for r in expect(label).splitlines() if 'AXTextArea' in r and '命令参数' in r]
            assert run('set', '#' + line.split()[0], params['input']) == '0'
            expect(label, '命令参数 list')
        else:
            assert re.search(r'AXTextArea[^\n]*\{\}', view)
        press('执行')
        check = 'checkpoint: no checkpoints yet' if params else marker.decode()
        view = wait(r'(?s)' + re.escape(label) + r'.*?AXStaticText[^\n]*(?:\{|checkpoint:).*?' +
                    ('' if params else re.escape(check)), absent=('AXBusyIndicator',))
        result = view.split(label, 1)[1].split('AXWindow', 1)[0]
        if params:
            assert check in result, result[:300]
        else:
            payload = json.JSONDecoder().raw_decode(result[result.index('{'):])[0]
            assert payload['ok'] and payload['effectState'] == 'reported', payload.keys()
            receipt_data(name, payload['data'])
            if name == 'dsh-image-gen':
                assert 'canvas' in json.dumps(payload['data']).lower()
        press('完成')
        expect('plugin.enabled.' + name, absent=('AXSheet',))
        print('PASS GUI actual result', name, action, check, flush=True)

    def cycle(name, version):
        toggle = 'plugin.enabled.' + name
        tool = 'plugin.tools.' + name
        press(toggle)
        wait(re.escape(toggle) + r' .* 0\s*\n', absent=(tool, 'plugin.page.' + name))
        print('PASS GUI disabled and unregistered', name)
        press(toggle)
        # 只确认固定目录验签过的本地包，测试资料没有模型。不同名称或版本绝不确认。
        expect('启用插件？', '信任并启用', name + ' · ' + version)
        press('信任并启用')
        wait(re.escape(toggle) + r' .* 1\s*\n', absent=('信任并启用',))
        expect(tool, *([] if name not in PAGES else ['plugin.page.' + name]))
        print('PASS GUI rebound and registered', name)

    def pages():
        press('主题设置…')
        expect(*['dsh-theme:catppuccin-' + flavor for flavor in ('latte', 'frappe', 'macchiato', 'mocha')])
        print('PASS GUI 4 native appearance entries')
        assert run('close', 'com_apple_SwiftUI_Settings_window') == '0'
        for name, marker in PAGES.items():
            press('plugin.page.' + name)
            expect('AXWebArea', marker, limit=45)
            if name == 'dsh-better-sidebar':
                press('文件')
                expect('AXWebArea', 'owned-note.txt')
            if name == 'dsh-project-manager':
                expect('AXWebArea', 'Owned group', 'Owned card')
            if name == 'dshmarket':
                expect('AXWebArea', '收藏', '已安装', '加入收藏', absent=('正在加载插件目录',))
                # 发现页会不断为新条目请求元数据。切到固定的本地收藏页，再检查每项退场。
                press('收藏')
                expect('AXWebArea', '已安装', '还没有收藏', absent=('AXCheckBox  加入收藏', '正在加载插件目录'))
                # 原版目录会在首屏渲染后继续读取更新信息，冷启场景必须先收到终态。
                # 另保留未结算退出时的隔离记录，不能把取消或无回执当作成功。
                with sqlite3.connect((root / 'state' / 'conversations.sqlite').as_uri() + '?mode=ro', uri=True) as db:
                    limit, last_change = time.monotonic() + 100, time.monotonic()
                    while time.monotonic() < limit:
                        pending = db.execute("SELECT count(*) FROM extension_calls WHERE package='dshmarket' "
                                             "AND status='running' AND method='http'").fetchone()[0]
                        if pending:
                            last_change = time.monotonic()
                        elif time.monotonic() - last_change > 1.5:
                            break
                        time.sleep(.2)
                    else:
                        raise AssertionError('市场目录请求未完成')
                print('PASS market HTTP requests settled before closing')
            print('PASS GUI original web workbench', name, marker)
        press('chat.row.owned')
        expect('chat.input', absent=('AXWebArea',))

    def uninstall(name):
        # 只移除此测试新建的独立资料，确认名称与当前固定条目相符。
        view = expect('plugin.uninstall.' + name)
        assert 'plugin.compat.' + name in view
        # NSAlert.runModal 可能先打开了确认框，AX 请求本身却未在超时前返回。
        # 不重复发送，请求后核对真实对话框和包名，不能只根据返回码确认。
        assert run('press', 'plugin.uninstall.' + name, required=False) in ('0', '-25204')
        view = expect('卸载“', '将停用插件并移除所有已下载版本', '取消')
        shown = re.search('卸载“(.+?)”', view).group(1)
        assert shown == name, (shown, name)
        press('卸载')
        expect('已下载插件', absent=('卸载“', 'plugin.uninstall.' + name, 'plugin.page.' + name))
        print('PASS GUI uninstalled', name, shown)

    return activate, invoke, cycle, pages, uninstall


def audit(root, n):
    with sqlite3.connect((root / 'state' / 'conversations.sqlite').as_uri() + '?mode=ro', uri=True) as db:
        for name in SELECT:
            method, params, _ = cases[name]
            args = json.dumps(params or {}, separators=(',', ':')).encode()
            digest = hashlib.sha256(args).hexdigest()
            rows = db.execute('SELECT c.id,c.status,c.args_hash,s.chat,s.instance FROM extension_calls c '
                              'JOIN extension_native_scopes s ON s.call=c.id WHERE c.package=? AND c.method=?',
                              (name, method)).fetchall()
            assert len(rows) == n and len({r[0] for r in rows}) == len({r[4] for r in rows}) == n, (name, rows)
            assert all(r[1:4] == ('reported', digest, 'owned') for r in rows), (name, rows)
            print('PASS settled', name, method, n, digest)


if __name__ == '__main__':
    # 工作台加载联网目录会保持异步 HTTP 请求。单测管理操作时不打开网页，
    # 完整工作台场景仍必须独立运行并核验退出、隔离和回执。
    lifecycle_only = sys.argv[-1] == '--lifecycle-only'
    if lifecycle_only:
        sys.argv.pop()
    if sys.platform != 'darwin' or not __debug__ or len(sys.argv) != 9:
        raise SystemExit('需要命令、动态库、应用可执行文件、窗口检查工具、六包归档、原版导入目录、测试目录和证据目录')
    os.umask(0o077)
    cli, lib, app, ax, archives, originals, root, output = (Path(v).resolve() for v in sys.argv[1:])
    sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p, C.c_char_p], C.c_int
    assets = app.parents[1] / 'Resources' / 'ExtensionAssets'
    versions = {pin['name']: pin['version'] + '+dunlin.3' for pin in pins()}
    assert versions.keys() == SELECT.keys()
    print('SCENARIO', 'window commands and lifecycle' if lifecycle_only else 'window commands, lifecycle and web workbench')
    prepare(root, assets, archives, originals)
    populate(root, assets)
    output.mkdir(mode=0o700)
    for n in (1, 2):
        with window(app, ax, root, output / str(n)) as (run, expect, process):
            activate, invoke, cycle, pages, uninstall = actions(run, expect, root)
            activate()
            for name in SELECT:
                invoke(name)
                if n == 1:
                    cycle(name, versions[name])
            if n == 1 and not lifecycle_only:
                pages()
            if n == 2:
                for name in SELECT:
                    uninstall(name)
                expect('本地库还没有插件')
        audit(root, n)
    with window(app, ax, root, output / '3') as (run, expect, process):
        expect('chat.row.owned', 'settings.open')
        assert run('press', 'settings.open') == '0'
        expect('com_apple_SwiftUI_Settings_window', 'DSH 兼容环境')
        assert run('press', '插件') == '0'
        expect('本地库还没有插件', absent=('plugin.page.dsh', 'plugin.enabled.dsh'))
    with owner(root / 'state') as db:
        assert call(db, 'extensions.list') == []
    assert not list((root / 'state' / 'extension-store').iterdir())
    print('PASS uninstalled plugins remain absent after restarting signed Copilot')
