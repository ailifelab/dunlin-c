#!/bin/bash
# 复用原生桌面对象和隔离测试库，只构建本次变动的命令投影。
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")/../.."
[[ $(uname -sm) == 'Darwin arm64' && $1 =~ ^[a-z][0-9]+$ ]]
out="$PWD/reports/q22/excerpt/$1"
mkdir "$out"
work=$(mktemp -d "$out/work.XXXXXX")
exec >"$out/run.log" 2>&1
trap 'rc=$?; echo "exit=$rc"; date -u' EXIT
date -u
sw_vers
mkdir "$work/home" "$work/tmp"
export HOME="$work/home" CFFIXED_USER_HOME="$work/home" TMPDIR="$work/tmp" CLANG_MODULE_CACHE_PATH="$work/tmp"
export XDG_CONFIG_HOME="$HOME" XDG_CACHE_HOME="$HOME" XDG_DATA_HOME="$HOME" XDG_STATE_HOME="$HOME"
lib="$PWD/build/q21-fx11/libdunlin-test.dylib"
prior="$PWD/build/desktop/xcode-Debug"
cli="$work/dunlin"
src=dunlin-command/src
files=(desktop/model_helpers.c build/q21-fx11/inputs.json "$src/desktop_knowledge.inc" "$src/desktop_providers.c" tests/q22-excerpt/{run.sh,excerpt.py} tests/cli_desktop_knowledge.py "$lib" "$prior/dunlin")
files+=("$prior/$src/"{main,view,policy,input,desktop_owner,desktop_owner_macos}.o)
files+=(modules/knowledge/knowledge.c desktop/desktop.c dunlin-copilot/macos/Sources/DunlinApp/Knowledge/KnowledgeView.swift)
shasum -a256 "${files[@]}" >"$out/inputs.sha256"
if [[ ${2:-} == baseline ]];then
    cli="$prior/dunlin"
else
    python3.12 -IB - "$work" "$lib" "$prior" "${2:-current}" <<'PY'
from pathlib import Path
import sys,subprocess,json,hashlib
w,lib,prior=map(Path,sys.argv[1:4])
mode=sys.argv[4]
assert mode in ('current','isolated','before')
meta=Path('build/q21-fx11/inputs.json')
assert hashlib.sha256(meta.read_bytes()).hexdigest()=='64854a3cdd4f21f44bdfbc39aa872a6d7b506955f94bc10bd28550490a01d7d9'
a=json.loads(meta.read_text())['command']
src=Path('dunlin-command/src')
obj=w/'providers.o'
objects=[prior/src/(n+'.o') for n in ('main','view','policy','input','desktop_owner','desktop_owner_macos')]
flags=[]
if mode!='current':
    # 并行历史命令可能尚未完成链接。通过只读映射隔离它，前后对照只改变摘录文件。
    frozen={'desktop_history.inc':'5c5d593cc40a38e2aa6f339cbd2bb69b14ae5b876644bafa09fc4956a2a0b979'}
    if mode=='before':
        frozen['desktop_knowledge.inc']='976c43e5e3a3d1ba5443a54f760a9dda45a250eba5a4c1f665393d6ad1b00b64'
    roots=[]
    for name,digest in frozen.items():
        file=Path('reports/q22/lead/sources')/digest
        assert hashlib.sha256(file.read_bytes()).hexdigest()==digest
        print('Q22 baseline',name,digest,flush=True)
        roots.append({'type':'file','name':str((src/name).resolve()),'external-contents':str(file.resolve())})
    overlay=w/'sources.json'
    overlay.write_text(json.dumps({'version':0,'use-external-names':False,'roots':roots}))
    flags=['-ivfsoverlay',str(overlay)]
subprocess.run(['cc',a[4],'-Wall','-Wextra','-Wpedantic','-O0','-std=c11','-D_DARWIN_C_SOURCE',
                '-DDUNLIN_CLI_DESKTOP_SDK','-Iinclude','-Ibuild/native-deps/macos26/include',*flags,'-c',
                src/'desktop_providers.c','-o',obj],check=True)
# 并行新增的助手历史入口在旧测试库中不存在，直接链接现有实现。
helper=w/'model_helpers.o'
subprocess.run(['cc',*a[4:18],'-c','desktop/model_helpers.c','-o',helper],check=True)
subprocess.run(['cc',a[4],obj,helper,*objects,lib,'-framework','LocalAuthentication','-framework','Foundation',
                '-ledit',*a[-22:-2],'-o',w/'dunlin'],check=True)
PY
fi
shasum -a256 "$cli" >"$out/binary.sha256"
testfile="$PWD/tests/q22-excerpt/excerpt.py"
(cd "$work"; python3.12 -IBu "$testfile" "$cli" "$lib")
shasum -a256 -c --quiet "$out/inputs.sha256"
shasum -a256 -c --quiet "$out/binary.sha256"
