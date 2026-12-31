"""核对桌面命令词表。每个增量显式列出，未归类或已撤项均报错。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path.cwd()/'tests/q22-parity'))
import re
import base
new = dict(grants='shell-set shell-clear', quota_wait='quota-wait quota-wait-pause', attachments='queue-show',
           collab='agent-limits agent-set-limits agent-tasks', helpers='helper-history',
           history='recovery-prepare', knowledge='knowledge-graph-incoming',
           plugins='plugin-client plugin-community-review plugin-job plugin-job-cancel plugin-jobs plugin-presentation plugin-presentation-set plugin-project plugin-session plugin-settings-set plugin-storage plugin-storage-get plugin-storage-set plugin-workbench',
           workspace='session-delete-stopped')
specs = base.specs() + [('mac',group,n,n) for group,names in new.items() for n in names.split()]
# 历史清单曾把这两个持久 Bash 命令留给其他宿主，当前 macOS 应显式核对它们。
source = base.source
registry = source.source(base.CMD/'desktop_features.inc')
if source.discover(source.source(base.CMD/'main.c'), source.source(base.CMD/'desktop_options.inc'),
                   registry, source.features_from_tree(), specs):
    raise AssertionError('发现没有接入桌面分派的命令组')


def check_help(usage):
    """核对签名 Command 的帮助输出，别名和缩写均保留原词。"""
    names = {r[2] for r in specs}
    assert len(names) == 407
    aliases = {f'preferences-{x}' for x in ('explain','set','show','themes')}
    short = {f'knowledge-memory-{x}' for x in ('get','search','read','remove')}
    direct = {n for n in names if re.search(r'(?<![a-z0-9-])'+re.escape(n)+r'(?![a-z0-9-])',usage)}
    assert names-direct == aliases | short, sorted(names-direct)
    assert 'preferences- is an alias for settings-' in usage
    assert 'knowledge-memory-list / -get / -search / -read / -remove' in usage
    assert all(n.replace('preferences-', 'settings-') in direct for n in aliases)
    assert {'shell-set','shell-clear','shell-status'} <= direct
    assert 'shell-set CHAT on|off   Save the preference with the signed helper' in usage
    return direct, aliases, short


if __name__ == '__main__':
    assert __debug__ and sys.platform == 'darwin' and len(sys.argv) == 2
    direct, aliases, short = check_help(Path(sys.argv[1]).read_text())
    print('PASS registered desktop commands', len(direct|aliases|short),
          'listed',len(direct),'aliases',len(aliases),'abbreviated',len(short))
