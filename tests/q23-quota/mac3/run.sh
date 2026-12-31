set -euC
T=tests/q23-quota/mac3
R=reports/q23/quota/mac3
export HOME=$PWD/$R/home CFFIXED_USER_HOME=$PWD/$R/home TMPDIR=$PWD/$R/tmp/ XDG_CONFIG_HOME=$PWD/$R/home
ulimit -c 0
python3 -B "$T/check.py" >"$R/preflight.log"
shasum -a 256 "$R/mac3host" "$R/mac3policy" "$R/host.o" "$R/AppKit.o" >"$R/hosts.sha256"
# 串行复用测试宿主，各场景各自分配身份、回环端口和 IPC 目录。
scenario(){
 name=$1
 shift
 rc=0
 "$@" >"$R/$name.log" 2>&1 || rc=$?
 printf '%s %s exit=%s\n' "$name" "$*" "$rc" >>"$R/results.log"
}
scenario online python3 -uB "$T/live.py" xcode retry
scenario race python3 -uB "$T/live.py" race
scenario tool python3 -uB "$T/live.py" xcode retry tool
scenario offline python3 -uB "$T/live.py" offline
scenario timing "$R/mac3host" timing
scenario recovery python3 -uB "$T/recovery.py"
python3 -B "$T/check.py" >"$R/after.log"
cmp "$R/preflight.log" "$R/after.log"
shasum -c "$R/hosts.sha256"
! grep -v 'exit=0$' "$R/results.log"
