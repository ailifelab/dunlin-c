"""单线程驱动生产选中、草稿、消息和停止方法。真实写入合成桌面库，控制回调的返回顺序。"""
from pathlib import Path
import hashlib
import os
import re
import subprocess
import tempfile
from macos_language_support import language_bridge, SIMPLIFIED

import sys

if len(sys.argv) != 2:
    raise SystemExit("usage: macos_chat_drafts.py PATH_TO_TEST_DYLIB")
lib = Path(sys.argv[1]).resolve(strict=True)
tests = Path(__file__).resolve().parent
repo = tests.parent
source = repo / 'dunlin-copilot/macos/Sources/DunlinApp'
workspace = (source / 'Workspace/WorkspaceStore.swift').read_text()
projects = (source / 'Workspace/ProjectStore.swift').read_text()
application = (source / 'App/App.swift').read_text()
quotas = (source / 'Agent/QuotaRecovery.swift').read_text()
welcome = (source / 'App/WelcomeViews.swift').read_text()
policy = (repo/'tests/macos_restart_policy.swift').read_text()


def part(text, key):
    pos = text.index('  ' + key)
    return text[pos:text.index('\n  }\n', pos)+5]


def code():
    segments = [part(workspace, key) for key in (
        'func openChat(', 'func selectChat(', 'func loadMessages(', 'private func publishRun(',
        'private func restoreUnsentDraft(', 'private func rememberRun(', 'private func forgetRun(',
        'func pauseChatsForQuit(', 'func cancelChatQuit(', 'func stopChatRun(', 'func stopSelectedChat(',
        'nonisolated func decode<')]
    segments.extend(part(projects, key) for key in (
        'func editDraft(', 'private func scheduleDraftSave(', 'func persistDraft(',
        'func restoreChatMetadata(', 'var canBrowseProjects:', 'func openProject('))
    segments.append(workspace[workspace.index('  var canNavigateChats:'):workspace.index('  var selectedChatStopping:')])
    segments.append(next(line for line in workspace.splitlines() if line.startswith('  func isChatRunning(')))
    quitline = next(line for line in application.splitlines() if 'store.draftSave?.cancel()' in line)
    finish = next(line for line in workspace.splitlines() if 'self.persistDraft(id, text: self.selected' in line)
    remember = workspace.index('            if !run.callbacks.isCancelled() || run.restartOnQuit {')
    guard = workspace[remember:workspace.index('\n            }',remember)+14]
    disabled = re.search(r'\.disabled\(\s*(store\.selected == nil [^\n]+)\)',welcome).group(1)
    suggestion = re.search(r'suggestion\(.+?, draft: (appText\("[a-z0-9_.-]+"\))\)',welcome).group(1)
    assert 'store.editDraft(draft)' in welcome
    pieces = '\n'.join(segments)
    quota = quotas[quotas.index('struct QuotaRecovery:'):quotas.index('  static func label(')] + '}'
    print('selected Swift inputs', hashlib.sha256((pieces+quitline+quota+finish+guard+disabled+suggestion+policy).encode()).hexdigest())
    return (tests/'macos_chat_drafts.swift').read_text().replace('// 生产方法', pieces).replace(
        '// 退出前落盘', quitline).replace('// 限额票据字段', quota).replace('// 结算时落盘', finish).replace(
        '// 迟到的提交', guard).replace('原始禁用条件', disabled).replace('原始建议', suggestion).replace(
        '// 恢复组合', policy.replace('@main struct', 'struct'))


# 不访问登录用户的设置或数据目录。每条路径都在关闭后用新 C 连接检查持久结果。
with tempfile.TemporaryDirectory(prefix='macos-chat-drafts-') as scratch:
    tmp = Path(scratch)
    for name in ('home', 'temp', 'config', 'data'):
        (tmp/name).mkdir()
    os.environ.update(HOME=str(tmp/'home'), CFFIXED_USER_HOME=str(tmp/'home'), TMPDIR=str(tmp/'temp'),
                      XDG_CONFIG_HOME=str(tmp/'config'), XDG_DATA_HOME=str(tmp/'data'),
                      CLANG_MODULE_CACHE_PATH=str(tmp/'modules'))
    swift = tmp/'Lifecycle.swift'
    swift.write_text(code())
    binary = tmp/'Lifecycle'
    subprocess.run(['swiftc', '-j', '1', '-swift-version', '5', '-parse-as-library',
                    '-module-cache-path', str(tmp/'modules'), '-I', str(source.parent/'CDesktop'),
                    '-Xcc', '-I'+str(repo/'include'), str(swift), str(source/'Chat/ChatStreamCursor.swift'),
                    str(source/'Agent/AgentTurnOutcome.swift'), str(source/'Agent/ChatRestart.swift'), str(lib),
                    *language_bridge(tmp), '-o', str(binary)], check=True, cwd=tmp)
    with tempfile.TemporaryDirectory(dir=tmp) as state:
        failed = []
        for mode in ('prepare', 'resume', 'project', 'quit', 'remote', 'changed', 'welcome', 'empty'):
            output = subprocess.check_output([str(binary), mode, state, *SIMPLIFIED], cwd=tmp, text=True)
            print(output, end='')
            if 'FAIL ' in output:
                failed.append(mode)
        if failed:
            raise SystemExit('FAIL draft retention: '+', '.join(failed))
