set -eu
d=reports/q23/schedule
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
sdk="$PWD/build/q22-h/libdunlin-test.dylib"
t=$(mktemp -d /private/tmp/qs.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t" CLANG_MODULE_CACHE_PATH="$t/cache"
name=$1
shift
log="$d/$name.log"
exec >"$log" 2>&1
date -u
sw_vers
pin(){
 shasum -a 256 "$app/Dunlin Copilot" "$app/Dunlin Copilot.debug.dylib" "$cli" "$sdk"
}
pin >"$d/$name.before"
trap 'pin >"$d/$name.after"; rm -rf "$t"' EXIT
failed=0
for case in "$@"; do
 echo "CASE $case"
 set +e
 if [[ "$case" = races || "$case" = interval ]]; then
   env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" NO_PROXY=127.0.0.1 python3 -Bu "tests/q23-schedule/$case.py" "$cli" "$sdk"
 elif [ "$case" = wake ]; then
   bash tests/q23-schedule/wake.sh "$t" "$cli" "$sdk"
 elif [[ "$case" = cross || "$case" = confirm ]]; then
   bash "tests/q23-schedule/$case.sh" "$t" "$cli" "$sdk"
 elif [[ "$case" = desktop_* || "$case" = macos_* ]]; then
   env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" NO_PROXY=127.0.0.1 python3 -Bu "tests/$case.py" "$sdk"
 else
   env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" NO_PROXY=127.0.0.1 python3 -Bu "tests/$case.py" "$cli" "$sdk"
 fi
 code=$?
 echo "EXIT $code"
 if [ "$code" != 0 ]; then failed=1; fi
 set -e
done
pin | diff -u "$d/$name.before" -
exit "$failed"
