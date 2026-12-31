#!/usr/bin/env bash
# 在已构建客户端核心的独立 Linux 验收容器中执行。只读构建目录，输出进入新目录。
set -euo pipefail
test "$(uname -s)" = Linux
test "$#" = 2 || { echo "usage: $0 BUILD NEW_EVIDENCE_DIR" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd -P)
build=$(cd "$1" && pwd -P)
umask 077
mkdir "$2"
out=$(cd "$2" && pwd -P)
cd "$root"
mkdir "$out"/{home,tmp,work,state}
export HOME="$out/home" TMPDIR="$out/tmp" XDG_CACHE_HOME="$out/home/cache" XDG_DATA_HOME="$out/home/data"
export XDG_CONFIG_HOME="$out/home/config" PYTHONDONTWRITEBYTECODE=1 DUNLIN_TEST_SQL_PROCESS=1 LC_ALL=C.UTF-8
unset PYTHONOPTIMIZE
ulimit -c 0
python=${PYTHON_BIN:-python3}
lib="$build/lib/libdunlin-desktop.so.1"
deps="$build/deps"
exec > >(tee "$out/results.log") 2>&1
date -u
uname -sm
"$python" -B -c 'import http.server,sqlite3,sys;print(sys.version);assert hasattr(http.server,"ThreadingHTTPServer") and __debug__'
# 测试直接包含两个宿主实现以进入私有分派函数，其余对象按产品的链接清单复用。
objects=()
while IFS= read -r source; do
    case "$source" in
        ../../desktop/desktop.c|../../desktop/ptc.c) continue;;
        ../../*.c) relative=${source#../../};;
        *) echo "unexpected core path $source" >&2; exit 2;;
    esac
    object="$build/obj/${relative%.c}.o"
    test -s "$object"
    objects+=("$object")
done < "$build/core-sources.list"
test "${#objects[@]}" -gt 0
for file in desktop/{authorization_v2,desktop,project_files,ptc}.c; do
    test "$build/obj/${file%.c}.o" -nt "$file" || { echo "rebuild core first: $file" >&2; exit 2; }
done
sha256sum "$lib" "$build/core-sources.list" desktop/{authorization_v2,project_files,ptc}.{c,h} desktop/desktop.c \
    tests/linux_workspace_approval.{c,py,sh} tests/desktop_{bound_workspace_reads,permission_modes}.py > "$out/inputs.sha256"
sha256sum "${objects[@]}" "$deps"/lib/{libjson-c,libsqlite3,libcurl,libssl,libcrypto}.a > "$out/linked.sha256"
cc -std=c11 -O1 -g -Wall -Wextra -UNDEBUG -D_GNU_SOURCE -DDUNLIN_WITH_DSH \
    -I"$deps/include" -Iinclude -Idesktop -Ivendor/libyaml/include -include modules/config_yaml/build_config.h \
    tests/linux_workspace_approval.c "${objects[@]}" \
    "$deps"/lib/{libjson-c,libsqlite3,libcurl,libssl,libcrypto}.a -lz -ldl -lpthread -lutil -lm -lpcre2-8 \
    $(pkg-config --libs gdk-pixbuf-2.0 libxml-2.0) -o "$out/approval"
sha256sum "$out/approval" >> "$out/inputs.sha256"
result=0
run_case() {
    local label=$1 code=0
    shift
    "$@" > "$out/$label.log" 2>&1 || code=$?
    echo "$label exit $code"
    tail -n 10 "$out/$label.log"
    if test "$code" != 0; then result=1; fi
}
run_case nested "$out/approval" "$out/work" "$out/state"
run_case direct "$python" -B tests/linux_workspace_approval.py "$lib"
run_case bound_workspace_reads "$python" -B tests/desktop_bound_workspace_reads.py "$lib"
# 旧回归单独保留原始日志和退出状态，不因新增检查通过而覆盖失败。
run_case permission_modes "$python" -B tests/desktop_permission_modes.py "$lib"
sha256sum -c --quiet "$out/inputs.sha256"
sha256sum -c --quiet "$out/linked.sha256"
exit "$result"
