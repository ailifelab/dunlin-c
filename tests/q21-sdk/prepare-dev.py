"""按内部 SDK 构建清单取本次工作树源码，第三方库来自经过校验的 .1 归档。"""
import re
from pathlib import Path


def prepare(root, dest, loop_pin, copy):
    script = Path('scripts/stage-agent-sdk.sh')
    copy(root / script, dest / 'dev' / script,
         'e06bc6cba8c07c6a53ff247c21af6937f0ce010d82623c6c694bdfb9bed7316e')
    source = (dest / 'dev' / script).read_text()
    # 没有离线 SQLite 合并源码。只替换第三方库构建段，保留所有 Dunlin 库重编。
    start = source.index('cc -O2 -fPIC -DSQLITE_ENABLE_FTS5')
    end = source.index('cp "$sqlite/sqlite3.h"', start)
    adapted = source[:start] + 'cp "$sqlite/libsqlite3.a" "$out/lib/"\n' + source[end:]
    adapted = adapted.replace('test -f "$sqlite/sqlite3.c"', 'test -f "$sqlite/libsqlite3.a"')
    (dest / 'dev' / 'stage-internal.sh').write_text(adapted)
    paths = set(map(Path, ('Makefile scripts/verify-sdk.sh tests/reusable_agent_host.cpp '
                           'tests/reusable_agent_host.py tests/worker_transport.c modules/json_fields.h '
                           'vendor/libyaml/License modules/tool_batch/scheduler.c').split()))
    # 跟随白名单内的源文件和私有头。只提取当前目标直接使用的一级目录。
    for pattern in re.findall(r'(?:hosts|vendor|modules)/[a-zA-Z0-9_.*/-]+\.c\b', source):
        files = list(root.glob(pattern))
        if not files:
            raise ValueError(pattern)
        paths.update(file.relative_to(root) for file in files)
    for folder in ('dunlin-compact/kernel dunlin-compact/platform dunlin-compact/runtime '
                   'dunlin-compact/plugins dunlin-compact/plugins/agent dunlin-compact/plugins/model '
                   'tests/embedded_agent').split():
        paths.update(p.relative_to(root) for p in (root / folder).iterdir()
                     if p.suffix in ('.c', '.cpp', '.py', '.h', '.inc'))
    for folder in {p.parent for p in paths} | set(map(Path, (
            'vendor/libyaml/include', 'include/dunlin', 'include/dunlin/compact', 'modules/config_yaml'))):
        if folder in (Path('.'), Path('modules'), Path('tests'), Path('scripts')):
            continue
        paths.update(p.relative_to(root) for p in (root / folder).iterdir() if p.suffix in ('.h', '.inc'))
    loop = Path('dunlin-compact/plugins/agent/loop.c')
    if loop not in paths or not re.fullmatch('[a-f0-9]{64}', loop_pin):
        raise ValueError('需要本轮 Loop 的完整独立摘要')
    for path in sorted(paths):
        copy(root / path, dest / 'dev' / path, loop_pin if path == loop else None)
    copy(root / 'tests/agent_async.c', dest / 'tests/agent_async.c')
    for name in ('prepare-dev.py', 'candidate.sh', 'admission.c'):
        copy(root / 'tests/q21-sdk' / name, dest / name)
