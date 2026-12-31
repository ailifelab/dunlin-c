"""在隔离目录中验证普通偏好回读、输入边界和 Command 互读。"""
from pathlib import Path
import sys
import subprocess
import os
import json

repo = Path(__file__).resolve().parents[2]
app = repo / 'dunlin-copilot/macos/Sources/DunlinApp'
area = repo / '.tmp/q22-settings'
assert sys.platform == 'darwin' and Path(os.environ['TMPDIR']).resolve() == area / 'tmp'
settings = app / 'Settings'
general = (settings / 'GeneralSettingsView.swift').read_text()
context = (settings / 'ContextSettingsView.swift').read_text()
remote = (settings / 'RemoteHostsSettingsView.swift').read_text()
assert 'value: $store.contextPreferences.summaryOutput' not in context, '摘要上限未经校验直接写入自动保存的偏好'
assert 'PreferenceReadback(' in general and 'PreferenceReadback(' in context, '缺少已保存偏好核对入口'
assert 'remote-host.details.' in remote, '缺少只读登记详情'
assert 'store.identityEpoch' in general and 'guard request == id' in general
assert 'if loadedEpoch == store.identityEpoch' in remote and 'DisclosureGroup("登记详情")' in remote
sys.path.insert(0, str(repo / 'tests'))
from cli_desktop_prefs import call, defaults, run, seed, show, write, writer, request, invoke


def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def verify(base):
    model = (app / 'Providers/Models.swift').read_text()
    media = (app / 'Platform/Media/MediaViews.swift').read_text()
    source = base / 'main.swift'
    # 截取原始 Codable 声明与产品读取逻辑，不加载图形宿主、设备或凭据。
    source.write_text('import Foundation\nimport CDesktop\n' +
        part(model, 'struct ContextPreferences:', '  func request(for p:ModelProfile') + '}\n' +
        part(model, 'struct KnowledgePreferences:', 'struct Chat: Codable') +
        part(media, 'struct MediaPreferences:', 'struct MediaCallRecord:') +
        part(context, 'enum ContextThreshold {', 'struct ContextStrategyInventory') +
        part(remote, 'private struct RegisteredRemoteHost:', 'struct RemoteHostsSettingsView:') +
        part(general, 'enum PreferenceSnapshot:', 'struct PreferenceReadback:') + r"""
let root = URL(fileURLWithPath: CommandLine.arguments[1])
let url = root.appendingPathComponent("settings.json")
let original = PreferenceSnapshot.general(GeneralPreferences(), "system", false)
let budget = PreferenceSnapshot.context(ContextPreferences())
if CommandLine.arguments[2] == "initial" {
    let rows = try JSONDecoder().decode([RegisteredRemoteHost].self, from: Data(contentsOf: root.appendingPathComponent("fixture.json")))
    var catalog = RemoteHostCatalog()
    catalog.replace(rows, focus: nil)
    catalog.show(2)
    precondition(catalog.visible.count == 1)
    catalog.query = " NODE-16 "
    precondition(catalog.page == 0 && catalog.visible.count == 1 && catalog.visible.first?.name == "node-16")
    catalog.query = "absent"
    precondition(catalog.visible.isEmpty)
    catalog.replace(rows, focus: "node-16")
    precondition(catalog.query.isEmpty && catalog.page == 2 && catalog.visible.first?.port == 2222)
    print("PASS Swift 读取 SDK 登记，跨页筛选、无命中、保存定位")
    for range in [1...8192, 25...95] {
        for n in range { precondition(ContextThreshold.integer(String(n), in: range) == n) }
        for bad in ["", " ", "+1", "-1", "1.5", "1e2", "999999999999999999999999", String(range.lowerBound-1), String(range.upperBound+1)] {
            precondition(ContextThreshold.integer(bad, in: range) == nil)
        }
    }
    precondition(original.read(in: root) == nil)
    let fresh = DesktopSettings(profileID: "synthetic", theme: "system", showReasoning: false)
    try JSONEncoder().encode(fresh).write(to: url, options: .atomic)
    precondition(original.read(in: root) == [] && budget.read(in: root) == [])
    print("PASS 整数完整范围、无效输入、文件缺失与旧版缺省值")
} else if CommandLine.arguments[2] == "edit" {
    precondition(original.read(in: root) == ["外观","文字大小","发送消息","显示公开推理摘要"])
    var prefs = try JSONDecoder().decode(DesktopSettings.self, from: Data(contentsOf: url))
    var g = prefs.general!
    precondition(g.sendKey == .commandReturn && g.textSize == .large)
    precondition(PreferenceSnapshot.general(g, "dark", true).read(in: root) == [])
    g.turnTimeout = .tenMinutes
    g.suggestSkillDrafts = true
    g.notifyOnCompletion = true
    g.projectInboxAutoTurn = true
    g.projectPTCOnly = true
    prefs.general = g
    var c = ContextPreferences()
    c.threshold = 0.63
    c.retainTurns = 5
    c.summaryOutput = 384
    c.automatic = false
    c.strategy = "recent"
    c.shortenToolOutput = true
    c.omitHistoryImages = true
    prefs.context = c
    try JSONEncoder().encode(prefs).write(to: url, options: .atomic)
    precondition(original.read(in: root)?.count == 9 && budget.read(in: root)?.count == 7)
    precondition(PreferenceSnapshot.general(g, "dark", true).read(in: root) == [])
    precondition(PreferenceSnapshot.context(c).read(in: root) == [])
    print("PASS CLI 修改后列出四项差异，Swift 写回后核对全部 16 项")
} else {
    precondition(original.read(in: root) == nil && budget.read(in: root) == nil)
}
""")
    binary = base / 'readback'
    library = Path(sys.argv[2]).resolve(strict=True)
    subprocess.run(['swiftc', '-module-cache-path', str(area / 'cache'), '-I', str(app.parent/'CDesktop'),
                    '-Xcc', '-I'+str(repo/'include'), str(library), '-Xlinker', '-rpath', '-Xlinker', str(library.parent),
                    str(settings / 'GeneralPreferences.swift'),
                    str(source), '-o', str(binary)], check=True, timeout=120)
    root = seed(base)
    file = root / 'settings.json'

    def swift(mode):
        subprocess.run([str(binary), str(root), mode], timeout=10, check=True)

    with writer(root) as (_, store):
        for i in range(17):
            host = dict(name=f'node-{i:02}', host='fixture.invalid', port=2222, user='fixture',
                        identity='/nonexistent/fixture/key', known_hosts='/nonexistent/fixture/known')
            request(store, 'remote_hosts.save', host=host, expectedRevision=0)
        rows = request(store, 'remote_hosts.list')
    (root / 'fixture.json').write_text(json.dumps(rows))
    public = invoke(root, '--identity', 'local', '--json', 'remote-host-show', 'node-16')
    assert public['registration'] == {k: rows[-1][k] for k in ('name', 'host', 'port', 'user', 'revision')}
    assert '/nonexistent/' not in json.dumps(public)
    print('PASS remote-host-show 公开字段与 SDK 一致，未输出路径')
    swift('initial')
    view = show(root)
    assert view['settings'] == defaults
    options = call(root, 'settings-explain')['options']
    for key, value in defaults.items():
        assert options[key]['default'] == value and options[key]['effect']
    write(root, view, 'theme', 'dark', 'text-size', 'large', 'send-key', 'command-return', 'show-reasoning', 'true')
    swift('edit')
    expected = dict(defaults, theme='dark', compression='recent', **{
        'text-size': 'large', 'send-key': 'command-return', 'show-reasoning': True, 'turn-timeout': 600,
        'completion-notice': True, 'suggest-skill-drafts': True, 'project-inbox-auto-turn': True,
        'project-ptc-only': True, 'threshold-percent': 63, 'retain-turns': 5, 'summary-output': 384,
        'automatic-compression': False, 'shorten-tool-output': True, 'omit-history-images': True})
    assert show(root)['settings'] == expected
    print('PASS settings-explain 默认值与 Swift → settings-show 回读')
    file.chmod(0o644)
    swift('reject')
    file.chmod(0o600)
    link = base / 'fixture'
    os.link(file, link)
    swift('reject')
    file.unlink()
    file.symlink_to(link)
    swift('reject')
    file.unlink()
    os.mkfifo(file)
    swift('reject')
    file.unlink()
    for data in (b'{', b'{}', b' ' * (1024 * 1024) + link.read_bytes()):
        file.write_bytes(data)
        swift('reject')
        assert file.read_bytes() == data
    print('PASS 拒绝非私有、硬链接、符号链接、管道、损坏、缺必填项、超限文件，读取不改写')


os.umask(0o077)
run(verify)
