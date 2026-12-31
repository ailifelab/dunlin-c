"""校验双向换端及回环证据，生成主线程需要的逐组记录。"""
from run import repo,out,sha,cli,sdk
import json
from pathlib import Path

def log(name):
    return (out/(name+'.log')).read_text()

assert all(('exit 0' == p.read_text().strip().splitlines()[-1])
           for prefix in ('mac1','extra') for p in out.glob(prefix+'-*.log'))
assert len(list(out.glob('mac1-*.log')))==15
assert log('legacy2').count('PASS legacy-switch')==3 and log('legacy2').count('PASS legacy-reopen')==3
assert log('readback1').count('general nil context nil')==3 and log('readback1').count('PASS legacy-readback')==3
host=log('compile').splitlines()[-1].split()[-1]
for name in ['cross1','effect1']:
    assert host in log(name) and sha(cli) in log(name) and sha(sdk) in log(name)
for word in ['PASS write','PASS read','PASS move','PASS delete','PASS keep','PASS archive',
             '旧版本删除被拒绝','Swift 名称路径搜索命中 false','PASS 4 次生产 Swift 方法宿主']:
    assert word in log('cross1')
assert 'PASS A13' in log('effect1') and 'PASS E12' in log('effect1')
assert 'mode fixture' in log('vault-check') and 'PASS' in log('mac1-desktop_chat_workspace')
rows=[]
def row(i,status,cli_result,gui,limits,*logs):
    files=[out/(x+'.log') for x in ('cross1','compile',*logs)]+[out/'start.sha256',out/'Host.generated.swift']
    assert all(f.is_file() and f.stat().st_size>0 for f in files)
    rows.append(dict(id=i,cli=cli_result,gui='独立宿主调用生产 Swift，未点击 GUI。'+gui,status=status,
                     evidence=[str(f.relative_to(repo)) for f in files],limits=limits))
ws='mac1-cli_desktop_workspace_plus'
row('A12','fail',
    '项目命令 projects、project、project-add、project-rename、project-show、project-search、project-expanded 核对目录、修订、折叠和重开。policy readOnly 命中 proj，无终端拒绝路径，重复目录和旧修订拒绝。',
    'ProjectsView.matches 命中名称和路径。ProjectStore 新增、折叠、改名、旧修订拒绝，重开读到 CLI 改名及展开。相同项目策略为 readOnly，搜索 readOnly 未命中。',
    '双端功能对齐缺口。Mac 目前仅支持项目名与路径查询，缺 CLI 独立策略、模型和可用性筛选。未操作文件选择器。',
    'mac1-cli_desktop_workspace','extra-cli_desktop_workspace',ws,'mac1-desktop_project_identity')
row('A13','pass',
    'project-set 预览确认模型、策略、说明、固定及取消固定。project-preview、project-references 对比内容和 SHA。16 KiB 边界、路径越界、旧摘要和取消均验。',
    '保存 m2/noTools、说明和固定资料，重开 CLI m0/readOnly，新聊天恢复 m0。文件改变先拒绝未预览确认。生产选择值交 C 回环，未选正文 0 次，已选 1 次，指令两次可见，noTools 工具为 0，旧 SHA 零新增请求。',
    '模型清单为合成 m0/m2，回环请求使用合成模型。未运行真实服务商。',ws,'effect1')
row('A14','fail',
    'project-rebind 核物理移动和不同目录。project-remove keep/archive 与 project-delete 含归档聊天，预览、取消、成员变化、事务回滚和保留磁盘文件均验。',
    'saveProject(relink:) 移动后同步聊天。Swift 重开 CLI keep/archive 检查原目录、草稿、归档和四条消息。执行删除确认后的产品请求，删除普通和归档聊天各一，其他聊天及文件保留。',
    '双端功能对齐缺口。ProjectStore.removeProject 仅发 delete，未发现从 Mac 发起 keep/archive 的入口。未执行 AppKit 弹窗。',ws,'mac1-macos_project_remove','mac1-desktop_project_identity')
row('A15','pass',
    'session-project、session-workspace、session-bind、session-clear 核项目修订、解绑、迁入、独立目录、清空及替换目录时拒绝，历史与草稿保持。',
    'ChatWorkspaceView 对应预览取消、确认绑定，CLI 解绑后 Swift 确认清空。CLI 迁入后 Swift 解绑再迁入。补充 C 回环实际读取工具，换目录后原消息保持，失效、重复与事务失败不提交。',
    '工具与历史副作用另由正式 C 服务配合回环验证。未操作系统目录面板。',ws,'mac1-desktop_chat_workspace')
row('A16','unverified',
    'remote-host-list/show/save/remove 覆盖终端路径、取消、keep-paths、端口、同名冲突、旧版本、双身份、128 条上限、事务回滚及零代理记录。',
    'RemoteHostDraft 拒绝旧身份与端口 65536，保存 2222，CLI 编辑为 3333。Swift 重新筛选，路径保留。用旧版本删除被拒绝，最新版本移除后列表为空。',
    '已证明登记版本冲突保护。矩阵另要求按引用阻止删除，未证明存在独立业务引用时的拦截。未发起 SSH。','mac1-cli_desktop_remote_settings','mac1-macos_remote_hosts_settings')
row('E12','fail',
    'settings-show/themes/explain/set 与 preferences 四个别名实测。三种旧版最小权限对象均可读写，逐键默认值、变更、冲突、旧 etag、错误身份、非私有文件和无效主题核对。CLI 读回 Swift 导出的全部 19 项。四次纯文本请求中外部聊天固定 request，本地默认变化进入运行快照，工具记录为零。',
    'restoreDesktopSettings、saveSettings、PreferenceSnapshot 和 refreshThemes 经真实存储验证。三种旧设置冷启、切换、保存和 CLI 改后重开均保留权限。首次保存前，旧文件在通用、上下文核对均返回 nil，完整格式对照全部通过。Swift 读取 CLI 已装主题与默认权限，改回 system/request 后 CLI 重读一致。',
    'GeneralSettingsView.swift 的 PreferenceSnapshot 仍直接解码旧文件，首次保存前核对失败。未申请系统通知授权、检查视觉效果或触发实际协作任务。','legacy2','readback1','mac1-q23-lead-legacy','mac1-cli_desktop_prefs','mac1-cli_desktop_prefs_gui','mac1-cli_desktop_prefs_owner','effect1')
row('E13','unverified',
    '原包 web-search-show 读到修订 1、2、3 及开、开、关，web-search-check 禁用状态、错误路由、拒绝与取消通过。独立命令用测试库补验 enable/key/disable/key-clear、锁定、回滚、轮换和清理。',
    'WebSearchSettingsView.refresh/update 直连 C，拒绝 NUL，写入 1，读取独立命令轮换后的 2，停用 3，无残留样本。合成回环与注入传输验搜索、取消、批量合并及凭据隐私。',
    '未使用系统钥匙串或真实 Exa。独立命令替换了凭据适配器，不据此推断签名包内命令的真实密钥读写或在线检索。','mac1-cli_desktop_search','mac1-desktop_web_search','mac1-desktop_web_search_settings','vault-build','vault-check','mac1-macos_settings_feedback')
assert [r['id'] for r in rows]==['A12','A13','A14','A15','A16','E12','E13']
(out.parent/'rows.json').write_text(json.dumps(rows,ensure_ascii=False,indent=2)+'\n')
print('PASS 七行 schema、证据路径、宿主与原包 CLI、SDK 摘要、关键行为回执')
