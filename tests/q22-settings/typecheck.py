"""仅检查修改的三个主文件。其余文件提供跨文件声明，不编译或链接应用。"""
import os
from pathlib import Path
import shlex
import subprocess
import sys

app = Path('dunlin-copilot/macos/Sources/DunlinApp')
cache = Path('.tmp/q22-settings/cache').resolve()
assert sys.platform == 'darwin' and Path(os.environ['CLANG_MODULE_CACHE_PATH']).resolve() == cache
targets = {app / 'Settings' / (prefix + 'SettingsView.swift') for prefix in ('General', 'Context', 'RemoteHosts')}
assert all(p.is_file() for p in targets)
args = ['swiftc', '-frontend', '-typecheck', '-swift-version', '5', '-target', 'arm64-apple-macosx26.0',
        '-sdk', os.environ['SDKROOT'], '-module-cache-path', str(cache), '-I', str(app.parent / 'CDesktop'),
        '-Xcc', '-Iinclude', '-module-name', 'DunlinCopilot']
# 沿用当前 Xcode 的宏加载路径，避免把 SwiftUI.State 当作普通存储属性。
job = shlex.split(subprocess.check_output(['swiftc', '-driver-print-jobs', '-typecheck',
                                           str(app / 'Settings/GeneralSettingsView.swift')], text=True))
for i, arg in enumerate(job):
    if arg in ('-external-plugin-path', '-in-process-plugin-server-path', '-plugin-path'):
        args.extend([arg, job[i+1]])
for path in sorted(app.rglob('*.swift')):
    if path in targets:
        args.append('-primary-file')
        print('checking', path, flush=True)
    args.append(str(path))
rc = subprocess.run(args, timeout=160).returncode
if rc:
    raise SystemExit(rc)
print('PASS')
